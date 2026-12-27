# WUDD Rescue - Wii U Disc Dumper for scratched discs

A fork of [WUDD](https://github.com/wiiu-env/wudd) by Maschell that is much better at dumping scratched discs.

> **Vibe-coded with [Claude](https://claude.ai) (Anthropic).** The changes in this fork were written by AI and tested by hand on a real Wii U. Use at your own risk.

## What's different from the original?

**WUD / WUX**
* If a 4 MiB block fails, it is **re-read sector by sector**. In that case the original filled up to 127 perfectly readable sectors with zeros and closed and re-opened the drive for every single sector. That's why auto-skip was so extremely slow.
* Every bad sector is **read several times** (2 attempts at the start of a damaged area, 1 inside it). Many scratched sectors are readable on the 2nd try. It is deliberately not more: every failed read brings the console closer to marking the disc as `DIRTY_DISC`.
* The drive stays **open** on errors. Before retrying, the dumper checks whether the drive still responds by reading the last good sector (no long seek back to sector 0). If it doesn't, the dumper first waits for the disc to spin up again on its own and only then re-opens the drive, with increasing pauses.
* If the drive stops responding completely, a separate message is shown and the dumper **automatically tries to wake it up again after 8 seconds** (press **B** to try right away). The dump continues at the same position.
* In auto-skip mode, a sector that made the drive stop responding twice is skipped instead of being read again.
* **Auto-skip (Y)** can be turned on at any time and skips large damaged areas faster (after 4 bad sectors in a row, in steps of up to 4 MiB).

**.app (GM partitions)**
* Same here: sector-by-sector re-reading with several attempts and waking up the drive, including the automatic retry.
* An unreadable sector no longer aborts the dump. Instead you get a prompt: **Y** = rescue mode (unreadable sectors are filled with zeros), **B** = try again, **X** = abort. Rescue mode can also be turned on with **Y** at any time while dumping.
* At the end the dumper shows which .app files are affected and writes `rescue-log.txt` to the dump folder.

**Resume after a restart (optional)**
* If the console marks the disc as dirty (`DIRTY_DISC`), no software can wake the drive up anymore, only a restart helps. So the dumper saves its progress every 256 MiB, when the drive stops responding and when you abort with **X**.
* After restarting the console, start the same dump again. If an unfinished dump of this disc is found, you're asked: **A** = continue where it stopped, **B** = start over. If the drive gets stuck at the same spot again right away, press **Y** (several times) to jump 16 / 32 / 64 / 128 / 256 MiB ahead when continuing (WUD/WUX only; the jumped part is filled with zeros).
* WUD/WUX: continues at the saved sector. A continued dump has no MD5/SHA1 hashes of the whole disc. A continued .wux may be slightly bigger, because sectors from before the restart are not de-duplicated against new ones.
* .app: files that were finished before are not dumped again (listed in `resume-done.txt` in the partition folder); the file that was being dumped starts over.
* Tip: abort with **X** before restarting, so all data is properly written to the SD card.

**Log**
* The log now shows how many sectors were recovered by re-reading and how many were skipped. Skipped sectors are listed as ranges instead of line by line.

## Important

No software can recover data the drive really cannot read. Sectors filled with zeros are broken:
* A dump with skipped sectors will **not** match the hashes of a clean dump.
* If such a sector is in data the game uses, the game may crash or glitch at that point. If it's in unused space (padding), you won't notice anything.
* Tip: If a dump had errors, clean the disc and try again. Thanks to the re-reading you often get a complete dump on the second run.

**Repair mode (.wud only)**
* Main menu → **Repair .wud dump**. Insert the disc (ideally after cleaning it). The dumper reads the skipped sectors listed in the newest log of that disc again and writes the ones it can read now directly into the existing `game.wud` / `game.wud.partXX` on the SD/USB.
* Sectors that are still unreadable are written to a new log (`...-repair.txt`), so you can simply run the repair again later (e.g. after the drive stopped with `DIRTY_DISC`: eject/re-insert in the Wii U Menu, then repair again).
* Large damaged areas are not hammered: after 32 unreadable sectors in a row the rest of that area is left for the next run.

## Checking a dump with skipped sectors (PC)

`tools/wud-check.py` shows where the zero-filled sectors of a .wud dump are: in empty space (harmless), or in which .app file of the game/update/DLC.

```sh
python3 tools/wud-check.py "/path/to/dump folder"
```

The folder must contain `game.wud` (or the `.partXX` files), `game.key` and the WUDD Rescue log. To see the .app files, the Wii U common key is read from Cemu's `keys.txt` (line ending in `# Common`) or given with `--common-key`. Needs Python 3 with `cryptography` (Arch: `sudo pacman -S python-cryptography`). `--all` lists every affected range.

## Converting a .wud to .wux (PC)

```sh
python3 tools/wud2wux.py "/path/to/dump folder"   # or game.wud / game.wud.part01
```

Writes `game.wux` next to the .wud (lossless, identical sectors are stored once). Works with split `.partXX` files too.

### Add the disc key to Cemu

```
python3 tools/add-key.py "/path/to/dump folder"
```

Asks for the game name and appends a line like `<key> # New Super Luigi U [EUR, WUD] (ARSP)` to Cemu's `keys.txt` (section `# --- Meine Keys ---`). Disc ID and region come from the folder name (`WUP-P-ARSP`), WUD/WUX from the files. Skips keys that are already there and keeps a `keys.txt.bak`.

## Installation

Copy `wudd-rescue.wuhb` to `sd:/wiiu/apps/wudd-rescue/`. The original WUDD can stay installed alongside it.

Prebuilt versions are available under [Releases](../../releases). To build it yourself, see [Building Using the Dockerfile](#building-using-the-dockerfile) below.

---

# WUDD - Wii U Disc Dumper

Inspired by [wudump](https://github.com/FIX94/wudump) by FIX94.

## Features

* Dump a Wii U disc in WUD (uncompressed) or [WUX](https://gbatemp.net/threads/wii-u-image-wud-compression-tool.397901/) (lossless compression) format, including the game key.
* Dump the GM partitions (Game, Updates, and DLC) of a Wii U disc as `.app`, `.h3`, `.tmd`, `.tik`, and `.cert` files.
* Supports dumping to SD (FAT32) and USB (NTFS only). When dumping to an SD card, files are split into 2 GiB parts due to the FAT32 file-size limitation.
* Save disc hashes to the SD card. **Hash disc** hashes the disc without saving any disc data.

Files are dumped to `/wudump/[DISC-ID]/`.

The disc ID of a game can be found on the disc (e.g. `WUP-P-ARDP` for the EUR version of Super Mario 3D World). If WUDD cannot determine the disc ID, `DISC` followed by a timestamp is used instead.

If you want to create a partial dump (with skipped sectors represented by `00` bytes) for discs with unreadable sectors, you can avoid manually selecting the skip-sectors option for each error by pressing **Y** when an error occurs. This activates auto-skip mode.

## How to Merge Split Files

When you dump a `.wux` or `.wud` file to an SD card, it is split into 2 GiB parts due to the FAT32 file-size limitation.

To merge the parts, you can use the Windows `copy` command:

```cmd
copy /b game.wux.part01 + game.wux.part02 game.wux
```

## Dependencies

WUDD requires an [Environment](https://github.com/wiiu-env/EnvironmentLoader) (e.g. Tiramisu or Aroma) with [MochaPayload](https://github.com/wiiu-env/MochaPayload) (Nightly-MochaPayload-20220725-155554 or newer).

Build dependencies:

* [wut](https://github.com/devkitPro/wut)
* [libmocha](https://github.com/wiiu-env/libmocha)
* [libntfs](https://github.com/wiiu-env/libntfs)

## Build Flags

### Logging

Building with `make` only logs errors via `OSReport`. To enable logging via the [LoggingModule](https://github.com/wiiu-env/LoggingModule), set `DEBUG` to `1` or `VERBOSE`.

* `make` — Logs errors only via `OSReport`.
* `make DEBUG=1` — Enables information and error logging via the [LoggingModule](https://github.com/wiiu-env/LoggingModule).
* `make DEBUG=VERBOSE` — Enables verbose information and error logging via the [LoggingModule](https://github.com/wiiu-env/LoggingModule).

If the [LoggingModule](https://github.com/wiiu-env/LoggingModule) is not present, WUDD falls back to UDP logging on port `4405` and [CafeOS](https://github.com/wiiu-env/USBSerialLoggingModule) logging.

## Building Using the Dockerfile

You can use the provided Dockerfile to build WUDD inside a Docker container. This means you don't need to install the build dependencies on your host system.

```sh
# Build the Docker image (only needed once)
docker build . -t wudd-builder

# Build
docker run -it --rm -v ${PWD}:/project wudd-builder make

# Clean
docker run -it --rm -v ${PWD}:/project wudd-builder make clean
```

## Formatting the Code Using Docker

You can format the source code using the provided ClangFormat Docker image:

```sh
docker run --rm -v ${PWD}:/src ghcr.io/wiiu-env/clang-format:13.0.0-2 -r ./source -i
```
