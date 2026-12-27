#!/usr/bin/env python3
"""Add the game.key of a WUDD dump to Cemu's keys.txt.

Usage:
    python3 tools/add-key.py "/path/to/dump folder"   (default: current folder)

Asks for the game name and writes a line like this under "# --- Meine Keys ---":
    2829df9d2d2832232c9ca82b05add6c8 # New Super Luigi U [EUR, WUD] (ARSP)

The disc ID (e.g. ARSP) comes from the dump folder name (WUP-P-ARSP),
the region from its 4th letter, WUD/WUX from the files in the folder.
"""
import os
import re
import sys

KEYS_CANDIDATES = ["~/.var/app/info.cemu.Cemu/data/Cemu/keys.txt",
                   "~/.local/share/Cemu/keys.txt",
                   "~/.config/Cemu/keys.txt"]
SECTION = "# --- Meine Keys ---"
REGIONS = {"P": "EUR", "E": "USA", "J": "JPN", "K": "KOR", "Z": "EUR", "A": "ALL"}


def find_keys_txt():
    for p in KEYS_CANDIDATES:
        p = os.path.expanduser(p)
        if os.path.isfile(p):
            return p
    sys.exit("Cemu keys.txt not found. Looked in:\n  " + "\n  ".join(KEYS_CANDIDATES))


def main():
    if sys.argv[1:2] in (["-h"], ["--help"]):
        print(__doc__)
        return
    folder = os.path.abspath(sys.argv[1] if len(sys.argv) > 1 else ".")
    key_path = os.path.join(folder, "game.key")
    if not os.path.isfile(key_path):
        sys.exit("No game.key in %s" % folder)
    key = open(key_path, "rb").read()
    if len(key) != 16:
        sys.exit("game.key must be 16 bytes, it is %d" % len(key))
    key_hex = key.hex()

    m = re.search(r"WUP-[A-Z]-([A-Z0-9]{4})", os.path.basename(folder))
    if not m:
        sys.exit("No disc ID like WUP-P-ALCP in the folder name: %s" % os.path.basename(folder))
    disc_id = m.group(1)
    region = REGIONS.get(disc_id[3], disc_id[3])

    names = os.listdir(folder)
    if any(n.startswith("game.wux") for n in names):
        fmt = "WUX"
    elif any(n.startswith("game.wud") for n in names):
        fmt = "WUD"
    else:
        fmt = None

    keys_txt = find_keys_txt()
    text = open(keys_txt, encoding="utf-8", errors="replace").read()
    for line in text.splitlines():
        if line.strip().lower().startswith(key_hex):
            print("This key is already in keys.txt:\n  " + line.strip())
            return

    print("Disc ID: %s   Region: %s   Format: %s" % (disc_id, region, fmt or "?"))
    name = input("Game name: ").strip()
    if not name:
        sys.exit("No name given, nothing changed.")
    tags = region + (", " + fmt if fmt else "")
    entry = "%s # %s [%s] (%s)" % (key_hex, name, tags, disc_id)

    if text and not text.endswith("\n"):
        text += "\n"
    if SECTION not in text:
        text += "\n" + SECTION + "\n"
    text += entry + "\n"
    with open(keys_txt + ".bak", "w", encoding="utf-8") as f:
        f.write(open(keys_txt, encoding="utf-8", errors="replace").read())
    with open(keys_txt, "w", encoding="utf-8") as f:
        f.write(text)
    print("Added to %s:\n  %s\n(Backup: keys.txt.bak) Restart Cemu." % (keys_txt, entry))


if __name__ == "__main__":
    main()
