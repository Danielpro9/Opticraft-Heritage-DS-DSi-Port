#!/usr/bin/env python3
"""Turns the heap report of a DS log into function names and a per-area total.

    symbolize_heapsites.py <debug.log> <OptiCraftDs*.elf>

Takes the last "heapprof" report of the log (its "heapsite <bytes>B x<count>
<addr> <addr> <addr>" lines), resolves each return address with addr2line
against the ELF of the exact build that wrote the log, and prints the sites
by size with an area guessed from the names.
"""
import re
import subprocess
import sys

log, elf = sys.argv[1], sys.argv[2]
lines = open(log, errors="replace").read().split("\n")
start = max(i for i, l in enumerate(lines) if "heapprof tracked" in l)
sites = []
for l in lines[start + 1:]:
    m = re.search(r"heapsite (\d+)B x(\d+) ([0-9a-f]{8}) ([0-9a-f]{8}) ([0-9a-f]{8})", l)
    if m:
        sites.append((int(m.group(1)), int(m.group(2)), [m.group(3), m.group(4), m.group(5)]))
    elif sites and "heapsite" not in l and "slabs" not in l and "bootpool" not in l:
        break
addrs = sorted({a for _, _, chain in sites for a in chain})
tool = "arm-none-eabi-addr2line"
for cand in ["/opt/wonderful/toolchain/gcc-arm-none-eabi/bin/arm-none-eabi-addr2line"]:
    try:
        subprocess.run([cand, "--version"], capture_output=True, check=True)
        tool = cand
    except Exception:
        pass
out = subprocess.run([tool, "-f", "-C", "-e", elf] + ["%x" % (int(a, 16) & ~1) for a in addrs],
                     capture_output=True, text=True).stdout.split("\n")
names = {a: out[i * 2].strip() for i, a in enumerate(addrs)}
AREAS = [("chunks", r"Chunk|ExtendedBlockStorage|NibbleArray"), ("mallas/render", r"WorldRenderer|Render|Tessellator|Mesh|Greedy|dsiCompile"),
         ("texturas", r"Texture|Image|stbi|png|Png|RenderEngine|Icon"), ("entidades", r"Entity|Model|Path|AI"),
         ("mundo", r"World|Provider|Lighting|Tick"), ("ítems/bloques", r"Item|Block|Recipe|Crafting"),
         ("interfaz", r"Gui|Font|Legacy|Hud|Hotbar|Canvas"), ("sonido", r"Sound|Audio|Music"), ("cadenas/mapas", r"string|map|Hash|NBT")]
totals = {}
print("%8s %6s  %s" % ("bytes", "count", "callers"))
for size, count, chain in sorted(sites, reverse=True):
    who = [names.get(a, a) for a in chain]
    area = next((k for k, pat in AREAS for w in who if re.search(pat, w)), "otros")
    totals[area] = totals.get(area, 0) + size
    print("%8d %6d  [%s] %s" % (size, count, area, " <- ".join(w[:60] for w in who)))
print("\nPor área (KB):")
for k, v in sorted(totals.items(), key=lambda kv: -kv[1]):
    print("  %-16s %7.1f" % (k, v / 1024))
