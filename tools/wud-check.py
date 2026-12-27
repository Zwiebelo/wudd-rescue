#!/usr/bin/env python3
"""
wud-check.py - shows where the skipped (zero-filled) sectors of a WUDD Rescue dump are.

It reads the partition table of a .wud and tells you for every skipped sector whether it
is in empty space (harmless), in the system partitions or in which .app file of which
game/update/DLC partition.

Usage:
    python3 wud-check.py <dump folder or game.wud> [--log LOG.txt] [--common-key HEX]

The dump folder must contain game.wud (or game.wud.part01, part02, ...), game.key and the
log file written by WUDD Rescue. The Wii U common key is needed to see the .app files; it is
read from Cemu's keys.txt (line with "# Common") if it isn't given with --common-key.
Without it, the script only shows the partitions.

Needs Python 3 and the "cryptography" module (Arch: sudo pacman -S python-cryptography,
Debian/Ubuntu: sudo apt install python3-cryptography) or "pycryptodome".
"""
import argparse
import glob
import os
import re
import struct
import sys

SECTOR_SIZE = 0x8000
WUD_SIZE = 0x5D3A00000
SPLIT_SIZE = 0x80000000
CONTENTS_HEADER_OFFSET = 0x18000  # 64 KiB manufacturer disc id + 32 KiB disc id
CONTENTS_HEADER_MAGIC = 0xCCA6E67B
VOLUME_HEADER_MAGIC = 0xCC93A4F5
PARTITION_ENTRY_SIZE = 128
CHUNK = 0x10000


# ---------------------------------------------------------------- AES
def _make_aes():
    try:
        from cryptography.hazmat.primitives.ciphers import Cipher, algorithms, modes

        def dec(key, iv, data):
            d = Cipher(algorithms.AES(key), modes.CBC(iv)).decryptor()
            return d.update(data) + d.finalize()

        return dec
    except ImportError:
        pass
    try:
        from Crypto.Cipher import AES

        def dec(key, iv, data):
            return AES.new(key, AES.MODE_CBC, iv).decrypt(data)

        return dec
    except ImportError:
        pass
    sys.exit("The Python module 'cryptography' is missing.\n"
             "  Arch:          sudo pacman -S python-cryptography\n"
             "  Debian/Ubuntu: sudo apt install python3-cryptography\n"
             "  or:            pip install cryptography")


aes_cbc_decrypt = _make_aes()


# ---------------------------------------------------------------- reading the (split) wud
class Wud:
    def __init__(self, path):
        if os.path.isdir(path):
            folder = path
            single = os.path.join(folder, "game.wud")
            if os.path.isfile(single):
                self.files = [single]
            else:
                self.files = sorted(glob.glob(os.path.join(glob.escape(folder), "game.wud.part*")))
        elif re.search(r"\.part\d+$", path):
            self.files = sorted(glob.glob(glob.escape(re.sub(r"\.part\d+$", "", path)) + ".part*"))
        else:
            self.files = [path]
        if not self.files or not all(os.path.isfile(f) for f in self.files):
            sys.exit("No game.wud / game.wud.partXX found in %s" % path)
        if os.path.basename(self.files[0]).endswith(".wux") or open(self.files[0], "rb").read(4) == b"WUX0":
            sys.exit("This script only works with .wud dumps, not .wux.")
        self.handles = [open(f, "rb") for f in self.files]
        self.split = len(self.files) > 1
        self.folder = os.path.dirname(os.path.abspath(self.files[0]))

    def read(self, offset, size):
        out = bytearray()
        while size > 0:
            if self.split:
                idx, inner = divmod(offset, SPLIT_SIZE)
                n = min(size, SPLIT_SIZE - inner)
            else:
                idx, inner, n = 0, offset, size
            if idx >= len(self.handles):
                raise IOError("Read beyond the end of the dump (offset 0x%X)" % offset)
            f = self.handles[idx]
            f.seek(inner)
            data = f.read(n)
            if len(data) != n:
                raise IOError("Read beyond the end of the dump (offset 0x%X)" % offset)
            out += data
            offset += n
            size -= n
        return bytes(out)


class Disc:
    def __init__(self, wud, disc_key):
        self.wud = wud
        self.key = disc_key

    def raw(self, offset, size):
        return self.wud.read(offset, size)

    def dec_fixed(self, offset, size):
        """Like WUDD's readDecrypted(..., IV=nullptr, useFixedIV=true): CBC from the start of the
        64 KiB chunk with IV 0, continuing over chunk borders."""
        start = offset // CHUNK * CHUNK
        end = -(-(offset + size) // CHUNK) * CHUNK
        data = self.raw(start, end - start)
        if self.key is None:
            plain = data
        else:
            plain = aes_cbc_decrypt(self.key, b"\0" * 16, data)
        return plain[offset - start: offset - start + size]

    def dec_file(self, cluster_offset, file_offset, size):
        """Like WUDD's readDecrypted(..., useFixedIV=false): every 64 KiB chunk is decrypted on its own,
        IV = 8 zero bytes + (file offset >> 16) as big endian."""
        if self.key is None:
            return self.raw(cluster_offset + file_offset, size)
        out = bytearray()
        used = file_offset
        while len(out) < size:
            total = cluster_offset + used
            block_start = total // CHUNK * CHUNK
            block_off = total - block_start
            iv = b"\0" * 8 + struct.pack(">Q", used >> 16)
            plain = aes_cbc_decrypt(self.key, iv, self.raw(block_start, CHUNK))
            n = min(size - len(out), CHUNK - block_off)
            out += plain[block_off: block_off + n]
            used += n
        return bytes(out)


# ---------------------------------------------------------------- FST
def parse_fst(data, section_block_size):
    if struct.unpack(">I", data[0:4])[0] & 0xFFFFFF00 != 0x46535400:
        raise ValueError("FST magic is wrong (wrong key?)")
    offset_factor, num_sections = struct.unpack(">II", data[4:12])
    sections = []
    pos = 0x20
    for _ in range(num_sections):
        addr, size = struct.unpack(">II", data[pos:pos + 8])
        sections.append((addr * section_block_size, size * section_block_size))
        pos += 0x20
    root = data[pos:pos + 16]
    last_entry = struct.unpack(">I", root[8:12])[0]
    strings_at = pos + last_entry * 16

    def name(off):
        s = strings_at + off
        return data[s:data.index(b"\0", s)].decode("utf-8", "replace")

    files = {}
    stack = [(last_entry, "")]  # (index after the last entry of the directory, path)
    for i in range(1, last_entry):
        while len(stack) > 1 and stack[-1][0] <= i:
            stack.pop()
        e = data[pos + i * 16: pos + i * 16 + 16]
        typ = e[0]
        name_off = struct.unpack(">I", e[0:4])[0] & 0xFFFFFF
        a, b = struct.unpack(">II", e[4:12])
        section = struct.unpack(">H", e[14:16])[0]
        full = stack[-1][1] + "/" + name(name_off)
        if typ & 1:
            # directory: b = index after its last entry
            stack.append((b, full))
        else:
            files[full] = (a * offset_factor, b, section)
    return sections, files


EMPTY = "Empty space (not used by the game)"


# ---------------------------------------------------------------- disc layout
def read_layout(disc, common_key):
    """Returns a list of (start, end, description) byte ranges and a list of warnings."""
    ranges = [(0, CONTENTS_HEADER_OFFSET + 0x8000, "Disc header")]
    warnings = []

    hdr = disc.dec_fixed(CONTENTS_HEADER_OFFSET, 0x800)
    if struct.unpack(">I", hdr[0:4])[0] != CONTENTS_HEADER_MAGIC:
        raise ValueError("Could not read the partition table. Is game.key the right disc key? "
                         "Or is the start of the disc missing in the dump?")
    disc_block = struct.unpack(">I", hdr[4:8])[0]
    num_partitions = struct.unpack(">I", hdr[28:32])[0]

    table_off = CONTENTS_HEADER_OFFSET + 0x800
    table = disc.dec_fixed(table_off, num_partitions * PARTITION_ENTRY_SIZE)
    partitions = []
    for i in range(num_partitions):
        e = table[i * PARTITION_ENTRY_SIZE:(i + 1) * PARTITION_ENTRY_SIZE]
        name = e[0:31].split(b"\0")[0].decode("ascii", "replace")
        num_vol = e[31]
        for v in range(num_vol):
            addr = struct.unpack(">I", e[32 + v * 4: 36 + v * 4])[0] * disc_block
            vh = disc.raw(addr, 64)
            magic, vblock, vsize, h3size, h3num, fst_size, fst_addr = struct.unpack(">7I", vh[0:28])
            if magic != VOLUME_HEADER_MAGIC:
                warnings.append("Partition %s: volume header unreadable (in a skipped area?)" % name)
                continue
            partitions.append({"name": name, "addr": addr, "block": vblock, "size": vsize * vblock,
                               "fst_size": fst_size, "fst_addr": fst_addr * vblock})

    for p in partitions:
        ranges.append((p["addr"], p["addr"] + p["size"], "Partition %s (padding/other data)" % p["name"]))

    # .app files of the GM (game/update/DLC) partitions
    si = next((p for p in partitions if p["name"].startswith("SI")), None)
    if si is None:
        warnings.append("No SI partition found, can't show .app files.")
        return ranges, warnings
    if common_key is None:
        warnings.append("No Wii U common key found, only partitions are shown (see --common-key).")
        return ranges, warnings
    try:
        si_fst = disc.dec_fixed(si["addr"] + si["fst_addr"], si["fst_size"])
        si_sections, si_files = parse_fst(si_fst, si["block"])
    except Exception as ex:  # noqa
        warnings.append("SI partition unreadable (%s), can't show .app files." % ex)
        return ranges, warnings

    def si_file(path):
        off, size, section = si_files[path]
        cluster = si["addr"] + si_sections[section][0]
        return disc.dec_file(cluster, off, size)

    mapped = set()
    for folder in sorted({p.rsplit("/", 1)[0] for p in si_files}):
        try:
            tik = si_file(folder + "/title.tik")
            tmd = si_file(folder + "/title.tmd")
        except Exception as ex:  # noqa
            warnings.append("%s: ticket/TMD unreadable (%s)" % (folder, ex))
            continue
        title_id = tik[0x1DC:0x1E4]
        gm_name = "GM" + title_id.hex().upper()
        gm = next((p for p in partitions if p["name"].startswith(gm_name)), None)
        if gm is None:
            warnings.append("Partition %s not found" % gm_name)
            continue
        title_key = aes_cbc_decrypt(common_key, title_id + b"\0" * 8, tik[0x1BF:0x1CF])
        count = struct.unpack(">H", tmd[0x1DE:0x1E0])[0]
        contents = []
        for c in range(count):
            rec = tmd[0xB04 + c * 0x30: 0xB04 + (c + 1) * 0x30]
            cid, idx, ctype, csize = struct.unpack(">IHHQ", rec[0:16])
            contents.append((cid, idx, ctype, csize))
        try:
            fst_size = next(c[3] for c in contents if c[1] == 0)
            enc = disc.raw(gm["addr"] + gm["fst_addr"], (fst_size + 15) // 16 * 16)
            gm_fst = aes_cbc_decrypt(title_key, b"\0" * 16, enc)
            gm_sections, _ = parse_fst(gm_fst, gm["block"])
        except Exception as ex:  # noqa
            warnings.append("%s: FST unreadable (%s), only the partition is shown." % (gm_name, ex))
            continue
        kind = {"0005000E": "update", "0005000C": "DLC"}.get(title_id.hex().upper()[:8], "game")
        for cid, idx, ctype, csize in contents:
            if idx == 0:
                start = gm["addr"] + gm["fst_addr"]
            elif idx < len(gm_sections):
                start = gm["addr"] + gm_sections[idx][0]
            else:
                continue
            ranges.append((start, start + max(csize, 1), "%s (%s) %08X.app" % (gm_name, kind, cid)))
        # Everything in this partition that is not part of an .app (gaps between the files,
        # space behind the last one) is unused.
        mapped.add(gm["name"])
    ranges = [(a, b, EMPTY if any(d == "Partition %s (padding/other data)" % m for m in mapped) else d) for a, b, d in ranges]
    return ranges, warnings


# ---------------------------------------------------------------- log / keys
def read_skipped(log_path):
    skipped = []
    for line in open(log_path, encoding="utf-8", errors="replace"):
        m = re.search(r"sector (\d+)-(\d+) \(", line)
        if m:
            skipped.append((int(m.group(1)), int(m.group(2))))
    return skipped


def find_common_key(arg):
    if arg:
        return bytes.fromhex(arg)
    candidates = [os.path.expanduser("~/.local/share/Cemu/keys.txt"),
                  os.path.expanduser("~/.var/app/info.cemu.Cemu/data/Cemu/keys.txt"),
                  os.path.expanduser("~/.config/Cemu/keys.txt")]
    for path in candidates:
        if not os.path.isfile(path):
            continue
        for line in open(path, encoding="utf-8", errors="replace"):
            m = re.match(r"\s*([0-9a-fA-F]{32})\s*#\s*common\b", line, re.I)
            if m:
                return bytes.fromhex(m.group(1))
    return None


def mib(n_sectors):
    return n_sectors * SECTOR_SIZE / 1024 / 1024


def main():
    ap = argparse.ArgumentParser(description="Shows where the skipped sectors of a WUDD Rescue .wud dump are.")
    ap.add_argument("dump", help="dump folder, game.wud or game.wud.part01")
    ap.add_argument("--log", help="WUDD Rescue log file (default: newest .txt in the dump folder)")
    ap.add_argument("--key", help="disc key: a .key file or 32 hex digits (default: game.key in the dump folder)")
    ap.add_argument("--common-key", help="Wii U common key as hex (default: from Cemu's keys.txt)")
    ap.add_argument("--all", action="store_true", help="list every affected range, not only a summary")
    ap.add_argument("--layout", action="store_true", help="print the disc layout that was found")
    args = ap.parse_args()

    wud = Wud(args.dump)
    log = args.log
    if not log:
        logs = sorted(glob.glob(os.path.join(glob.escape(wud.folder), "*.txt")), key=os.path.getmtime)
        # WUDD names its logs after the date, e.g. 2026-12-26-21-33-37.txt
        dated = [l for l in logs if re.match(r"\d{4}-\d{2}-\d{2}-.*\.txt$", os.path.basename(l))]
        logs = dated or [l for l in logs if not l.endswith("resume-done.txt")]
        if not logs:
            sys.exit("No log file found, use --log")
        log = logs[-1]
    skipped = read_skipped(log)

    if args.key:
        key_path = os.path.expanduser(args.key)
        if os.path.isfile(key_path):
            disc_key = open(key_path, "rb").read(16)
        else:
            try:
                disc_key = bytes.fromhex(args.key)
            except ValueError:
                sys.exit("--key: no such file and not a hex key: %s" % args.key)
        if len(disc_key) != 16:
            sys.exit("--key: the disc key must be 16 bytes")
    elif os.path.isfile(os.path.join(wud.folder, "game.key")):
        disc_key = open(os.path.join(wud.folder, "game.key"), "rb").read(16)
    else:
        disc_key = None  # discs without encryption (rare)
    disc = Disc(wud, disc_key)
    try:
        ranges, warnings = read_layout(disc, find_common_key(args.common_key))
    except Exception as ex:  # noqa
        sys.exit("Error: %s" % ex)

    if args.layout:
        print("Disc layout:")
        for a, b, d in sorted(ranges):
            print("  sector %8d - %8d  (%9.2f MiB)  %s" % (a // SECTOR_SIZE, (b - 1) // SECTOR_SIZE, (b - a) / 1024 / 1024, d))
        print()
    print("Dump:  %s" % ", ".join(os.path.basename(f) for f in wud.files))
    print("Log:   %s" % os.path.basename(log))
    total = sum(b - a + 1 for a, b in skipped)
    print("Skipped sectors in the log: %d (%.2f MiB)\n" % (total, mib(total)))
    for w in warnings:
        print("Note: " + w)
    if warnings:
        print()
    if total == 0:
        print("Nothing was skipped, the dump is complete.")
        return

    # Most specific description wins (.app before partition before header).
    ranges.sort(key=lambda r: (r[1] - r[0]))
    per_area = {}
    details = []
    for a, b in skipped:
        for s in range(a, b + 1):
            off = s * SECTOR_SIZE
            area = next((d for start, end, d in ranges if start <= off < end), EMPTY)
            per_area[area] = per_area.get(area, 0) + 1
            if details and details[-1][1] == s - 1 and details[-1][2] == area:
                details[-1][1] = s
            else:
                details.append([s, s, area])

    harmless = per_area.get(EMPTY, 0)
    print("%-62s %10s %10s" % ("Where", "Sectors", "MiB"))
    for area, n in sorted(per_area.items(), key=lambda x: -x[1]):
        print("%-62s %10d %10.2f" % (area, n, mib(n)))
    print()
    if args.all:
        for a, b, area in details:
            print("  sector %d-%d (%d): %s" % (a, b, b - a + 1, area))
        print()

    bad = total - harmless
    if bad == 0:
        print("RESULT: All skipped sectors are in empty space. The game data is complete!")
    else:
        apps = sorted({a for a in per_area if a.endswith(".app")})
        print("RESULT: %d sectors (%.2f MiB) are in used areas, %d sectors are in empty space." % (bad, mib(bad), harmless))
        if apps:
            print("These files are damaged (filled with zeros where the disc was unreadable):")
            for a in apps:
                print("  " + a)
            print("Damage in an 'update' or 'DLC' partition doesn't matter if you install the update/DLC separately.")
        print("Try the repair mode of WUDD Rescue after cleaning the disc to read these sectors again.")


if __name__ == "__main__":
    main()
