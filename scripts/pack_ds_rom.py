#!/usr/bin/env python3
"""Appends a NitroFS (the ROM's own read-only filesystem) to a built .nds.

The plain-DS build reads its game data from "nitro:/assets.pak", i.e. from
inside the ROM, because many flashcarts / loaders never let the running ROM
touch the card. CI builds the code-only ROM; this adds the data to it, so the
data (which is not ours to publish) never has to be in the repository.

    pack_ds_rom.py <in.nds> <assets.pak> <out.nds> [--name assets.pak]

What it writes after the last byte of the input ROM (all offsets absolute):
    FNT   root directory listing the single file
    FAT   one (start, end) entry
    "NitroFS!" right after the FAT -- libnds' nitroFSInit() uses it to check
          that card reads really reach this ROM
    file data, 512-byte aligned
and patches the header: FNT/FAT offset+size (0x40..0x4C), device capacity
(0x14), used ROM size (0x80, and 0x210 for DSi-enhanced headers) and the
header CRC16 (0x15E). Nothing else in the ROM is touched.
"""
import argparse
import os
import struct
import sys


def crc16(data, crc=0xFFFF):
    for b in data:
        crc ^= b
        for _ in range(8):
            crc = (crc >> 1) ^ 0xA001 if crc & 1 else crc >> 1
    return crc & 0xFFFF


def align(n, a):
    return (n + a - 1) // a * a


def build_fnt(name):
    nb = name.encode("ascii")
    assert 0 < len(nb) < 128
    # root: subtable offset 8, first file id 0, "parent" field = number of dirs
    head = struct.pack("<IHH", 8, 0, 1)
    sub = bytes([len(nb)]) + nb + b"\x00"
    fnt = head + sub
    return fnt + b"\x00" * (align(len(fnt), 4) - len(fnt))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("rom")
    ap.add_argument("pak")
    ap.add_argument("out")
    ap.add_argument("--name", default="assets.pak")
    a = ap.parse_args()

    rom = bytearray(open(a.rom, "rb").read())
    pak = open(a.pak, "rb")
    pak_size = os.path.getsize(a.pak)
    if len(rom) < 0x200:
        sys.exit("not a .nds")

    fnt = build_fnt(a.name)
    base = align(len(rom), 0x200)
    fnt_off = base
    fat_off = align(fnt_off + len(fnt), 4)
    fat_size = 8
    magic_off = fat_off + fat_size
    data_off = align(magic_off + 8, 0x200)
    data_end = data_off + pak_size
    fat = struct.pack("<II", data_off, data_end)

    rom.extend(b"\x00" * (fnt_off - len(rom)))
    rom.extend(fnt)
    rom.extend(b"\x00" * (fat_off - len(rom)))
    rom.extend(fat)
    rom.extend(b"NitroFS!")
    rom.extend(b"\x00" * (data_off - len(rom)))

    total = data_end
    cap = 0
    while (0x20000 << cap) < total:
        cap += 1

    struct.pack_into("<IIII", rom, 0x40, fnt_off, len(fnt), fat_off, fat_size)
    rom[0x14] = cap
    struct.pack_into("<I", rom, 0x80, total)
    if rom[0x12] & 0x02 and len(rom) > 0x214:
        struct.pack_into("<I", rom, 0x210, total)
    struct.pack_into("<H", rom, 0x15E, crc16(bytes(rom[0:0x15E])))

    with open(a.out, "wb") as f:
        f.write(rom)
        while True:
            chunk = pak.read(1 << 20)
            if not chunk:
                break
            f.write(chunk)
        pad = align(total, 0x200) - total
        if pad:
            f.write(b"\x00" * pad)
    print("wrote %s: %d bytes, nitro FNT@0x%x FAT@0x%x data@0x%x (%d), cap=%d"
          % (a.out, total, fnt_off, fat_off, data_off, pak_size, cap))


if __name__ == "__main__":
    main()
