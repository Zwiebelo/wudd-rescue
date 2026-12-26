#!/usr/bin/env python3
"""
wud2wux.py - compresses a .wud into a .wux (lossless, same format as WUDD / wudcompress).

Identical 32 KiB sectors (e.g. the big empty areas full of zeros) are stored only once.

Usage:
    python3 wud2wux.py <game.wud | game.wud.part01 | dump folder> [output.wux]

Without an output path, game.wux is written next to the .wud.
"""
import glob
import hashlib
import os
import re
import struct
import sys
import time

SECTOR_SIZE = 0x8000
WUD_SIZE = 0x5D3A00000
WUX_MAGIC_0 = b"WUX0"
WUX_MAGIC_1 = 0x1099D02E
READ_CHUNK = 128  # sectors per read (4 MiB)


def find_input(path):
    if os.path.isdir(path):
        single = os.path.join(path, "game.wud")
        if os.path.isfile(single):
            return [single], path
        parts = sorted(glob.glob(os.path.join(glob.escape(path), "game.wud.part*")))
        return parts, path
    if re.search(r"\.part\d+$", path):
        base = re.sub(r"\.part\d+$", "", path)
        return sorted(glob.glob(glob.escape(base) + ".part*")), os.path.dirname(os.path.abspath(path))
    return [path], os.path.dirname(os.path.abspath(path))


def read_all(files):
    for name in files:
        with open(name, "rb") as f:
            while True:
                data = f.read(READ_CHUNK * SECTOR_SIZE)
                if not data:
                    break
                yield data


def main():
    if len(sys.argv) < 2 or sys.argv[1] in ("-h", "--help"):
        sys.exit(__doc__)
    files, folder = find_input(sys.argv[1])
    if not files or not all(os.path.isfile(f) for f in files):
        sys.exit("No .wud found at %s" % sys.argv[1])
    total = sum(os.path.getsize(f) for f in files)
    if total != WUD_SIZE:
        print("Warning: the .wud is %d bytes, a full Wii U disc has %d bytes." % (total, WUD_SIZE))
    if total % SECTOR_SIZE:
        sys.exit("The .wud size is not a multiple of 32 KiB.")
    out_path = sys.argv[2] if len(sys.argv) > 2 else os.path.join(folder, "game.wux")
    if os.path.exists(out_path):
        sys.exit("%s already exists, delete it first." % out_path)

    sector_count = total // SECTOR_SIZE
    header = struct.pack("<4sIIIQI4x", WUX_MAGIC_0, WUX_MAGIC_1, SECTOR_SIZE, 0, total, 0)
    table_end = len(header) + sector_count * 4
    data_start = -(-table_end // SECTOR_SIZE) * SECTOR_SIZE

    index = [0] * sector_count
    seen = {}
    written = 0
    sector = 0
    start_time = time.time()
    with open(out_path, "wb") as out:
        out.write(header)
        out.write(b"\0" * (data_start - len(header)))  # table is written at the end
        for chunk in read_all(files):
            for pos in range(0, len(chunk), SECTOR_SIZE):
                data = chunk[pos:pos + SECTOR_SIZE]
                if len(data) != SECTOR_SIZE:
                    sys.exit("Unexpected end of file.")
                digest = hashlib.sha1(data).digest()
                ref = seen.get(digest)
                if ref is None:
                    ref = written
                    seen[digest] = ref
                    out.write(data)
                    written += 1
                index[sector] = ref
                sector += 1
            pct = sector * 100.0 / sector_count
            elapsed = time.time() - start_time
            print("\r%5.1f %%  (%d MiB written, %.0f s)" % (pct, written * SECTOR_SIZE // (1024 * 1024), elapsed), end="", flush=True)
        out.seek(len(header))
        out.write(struct.pack("<%dI" % sector_count, *index))
    print("\nDone: %s (%.2f GiB, ratio 1:%.2f)" % (out_path, os.path.getsize(out_path) / 1024 ** 3, total / os.path.getsize(out_path)))


if __name__ == "__main__":
    main()
