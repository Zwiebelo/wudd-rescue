# WUDD Rescue - Wii U Disc Dumper für zerkratzte Discs

Fork von [WUDD](https://github.com/wiiu-env/wudd) (Maschell), der Discs mit Kratzern deutlich besser dumpen kann.

## Was ist anders als beim Original?

**WUD / WUX**
* Schlägt ein 4-MiB-Block fehl, wird er **Sektor für Sektor neu gelesen**. Das Original hat in diesem Fall bis zu 127 eigentlich lesbare Sektoren mit Nullen gefüllt und für jeden Sektor das Laufwerk geschlossen und neu geöffnet. Das war der Grund, warum Auto-Skip so extrem langsam war.
* Jeder fehlerhafte Sektor wird **mehrmals gelesen** (4 Versuche am Anfang einer beschädigten Stelle, 2 Versuche innerhalb). Viele Kratzer sind beim 2. oder 3. Versuch lesbar.
* Das Laufwerk bleibt bei Fehlern **offen**. Vor einem erneuten Versuch wird geprüft, ob es noch reagiert (Sektor 0 wird gelesen). Wenn nicht, wird es mit Wartezeit neu geöffnet, damit die Disc wieder anläuft.
* Reagiert das Laufwerk gar nicht mehr, gibt es eine eigene Meldung. Mit **B** wird es wieder angeworfen, der Dump läuft an derselben Stelle weiter.
* **Auto-Skip (Y)** überspringt große beschädigte Bereiche schneller (ab 16 kaputten Sektoren am Stück in Schritten bis 2 MiB).

**.app (GM-Partitionen)**
* Auch hier: Sektor-für-Sektor-Nachlesen mit mehreren Versuchen und Aufwecken des Laufwerks.
* Bei einem nicht lesbaren Sektor bricht der Dump nicht mehr ab. Stattdessen kommt eine Abfrage: **Y** = Rettungsmodus (unlesbare Sektoren werden mit Nullen gefüllt), **B** = nochmal versuchen, **X** = abbrechen.
* Am Ende zeigt der Dumper, welche .app-Dateien betroffen sind, und schreibt `rescue-log.txt` in den Dump-Ordner.

**Log**
* Das Log zeigt jetzt, wie viele Sektoren durch erneutes Lesen gerettet und wie viele übersprungen wurden. Übersprungene Bereiche werden als Bereiche statt Zeile für Zeile aufgelistet.

## Wichtig

Daten, die das Laufwerk wirklich nicht lesen kann, kann keine Software zurückholen. Mit Nullen gefüllte Sektoren sind kaputt:
* Ein Dump mit übersprungenen Sektoren passt **nicht** zu den Hashes eines sauberen Dumps.
* Liegt so ein Sektor in Daten, die das Spiel benutzt, kann es an dieser Stelle abstürzen oder Fehler zeigen. Liegt er in ungenutztem Bereich (Padding), merkt man nichts.
* Tipp: Wenn ein Dump Fehler hatte, die Disc reinigen und es nochmal versuchen. Durch das Nachlesen bekommt man oft beim zweiten Durchlauf einen vollständigen Dump.

Installation: `wudd-rescue.wuhb` nach `sd:/wiiu/apps/wudd-rescue/` kopieren. Das Original-WUDD kann parallel installiert bleiben.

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
