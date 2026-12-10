#!/usr/bin/env python3
"""Checks a plain-DS ELF for references into the "dsiboot" section from
outside it: that code is reclaimed once the game has started (see
src/platform/BootCode.h), so a branch or a function pointer into it from
code that runs later jumps into reused memory (a data abort on the console).

    check_boot_code.py <OptiCraftDs.elf> [toolchain prefix]

Exit status 1 and a list of offenders when any is found.
"""
import re, subprocess, sys

elf = sys.argv[1]
tc = sys.argv[2] if len(sys.argv) > 2 else "arm-none-eabi-"

sections = {}
for line in subprocess.check_output([tc + "readelf", "-SW", elf], text=True).splitlines():
    m = re.match(r"\s*\[\s*\d+\]\s+(\S+)\s+\S+\s+([0-9a-f]{8})\s+([0-9a-f]+)\s+([0-9a-f]+)\s+\S+\s+(\S*)", line)
    if m:
        sections[m.group(1)] = (int(m.group(2), 16), int(m.group(4), 16), m.group(5))
if "dsiboot" not in sections:
    print("no dsiboot section: nothing to check")
    sys.exit(0)
lo, size, _ = sections["dsiboot"]
hi = lo + size

# Symbols that start inside dsiboot (the boot code itself).
syms = {}
for line in subprocess.check_output([tc + "nm", "-nC", elf], text=True).splitlines():
    parts = line.split(" ", 2)
    if len(parts) == 3:
        a = int(parts[0], 16)
        if lo <= a < hi:
            syms[a] = parts[2]

bad = []
# 1. Branches from code outside dsiboot.
dis = subprocess.run([tc + "objdump", "-d", "--no-show-raw-insn", elf], capture_output=True, text=True).stdout
func = None
in_boot = False
for line in dis.splitlines():
    m = re.match(r"^([0-9a-f]{8}) <(.*)>:$", line)
    if m:
        a = int(m.group(1), 16)
        func = m.group(2)
        in_boot = lo <= a < hi
        continue
    if in_boot:
        continue
    m = re.match(r"^\s*([0-9a-f]+):\s+(bl|blx|b|bx)\S*\s+([0-9a-f]+)\b", line)
    if m:
        t = int(m.group(3), 16)
        if lo <= t < hi:
            bad.append("branch %s (in %s) -> %08x %s" % (m.group(1), func, t, syms.get(t & ~1, "")))
        continue
    # ARM/Thumb veneers and literal pools: "ldr pc, [pc, #-4]" then the address word.
    m = re.match(r"^\s*([0-9a-f]+):\s+\.word\s+0x([0-9a-f]{8})", line)
    if m:
        t = int(m.group(2), 16)
        if lo <= t < hi and (t & ~1) in syms:
            bad.append("literal %s (in %s) -> %08x %s" % (m.group(1), func, t, syms.get(t & ~1, "")))

# 2. Function pointers in data (vtables, tables): words equal to a boot symbol.
import struct
data = open(elf, "rb").read()
for name, (addr, sz, flags) in sections.items():
    if name == "dsiboot" or "A" not in flags or "X" in flags or sz == 0:
        continue
    out = subprocess.run([tc + "objcopy", "-O", "binary", "--only-section=" + name, elf, "/dev/stdout"],
                         capture_output=True).stdout
    for off in range(0, len(out) - 3, 4):
        w = struct.unpack_from("<I", out, off)[0]
        if lo <= w < hi and (w & ~1) in syms:
            bad.append("pointer in %s at %08x -> %08x %s" % (name, addr + off, w, syms[w & ~1]))

# A boot function calling another boot function, or startGame's own callers
# at boot, is fine; anything else is listed.
allowed_callers = (
    "_sub_I_",                       # static constructors: run before main()
    "(in main)",                     # main() runs the boot sequence (LTO inlines it there)
    "(in _ZN9Minecraft3runEv)",      # run() calls startGame() once, before its loop
    "Enchantment::initEnchantmentsOnce()",  # behind initEnchantments()'s guard, set at boot
    "_ZN15CraftingManager11getInstanceEv",  # the instance is made in startGame() (Minecraft.cpp)
    "_ZN12BiomeGenBaseC2Ev",         # biomes are only constructed by BiomeGenBase::initialize()
)
real = [b for b in bad if not any(c in b for c in allowed_callers)]
for b in real:
    print(b)
print("%d reference(s) into dsiboot from outside it" % len(real))
sys.exit(1 if real else 0)
