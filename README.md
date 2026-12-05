# HP 3457A tools

Tools for keeping HP 3457A 6½-digit multimeters alive:

- **A diagnostic ROM** for the main controller: plug it in place of the firmware EPROM and it
  tests the board, the display, the keyboard, the HP-IB chip and the link to the analog board,
  naming what failed on the meter's own display.
- **Calibration backup and restore.** The diagnostic ROM can read out the cal constants over
  HP-IB even when the meter's own firmware won't run properly (for example with a dead A/D
  link), and write them back. A small cross-platform program, **calxfer**, does it through a
  Prologix GPIB adapter. Backups are compatible with WinGPIB's.
- **An emulator of the main controller** that boots the real firmware (MC6809, written in
  Forth), with a virtual front panel, fault injection and an emulated Prologix adapter, so all
  of the above can be tried without risking a meter.
- **Firmware analysis tools:** a Forth decompiler, a 6809 disassembler, ROM patching and
  checksum tools.

## Status (December 2026)

| | Emulator | Real meter |
|---|---|---|
| Diagnostic ROM test stages | all proven by the test suite | an early version ran on two meters (66511 and 66531 boards); the current one is not yet burned |
| Cal **backup** (read-only) | proven, also with WinGPIB itself | to do |
| Cal **restore** (writes cal RAM) | proven, including restoring corrupted cal RAM | **not yet**: under review |
| calxfer program | Windows GUI used by hand; Windows and Linux command line tested end to end; macOS not built yet | to do |

Assumptions still to be confirmed on hardware are marked **(verify)** in the code and docs.
Bench results and feedback are welcome.

> **No HP firmware is included.** The 3457A ROM is HP/Keysight copyrighted. The diagnostic
> ROM, calxfer and the emulator's own tests work without it; for the tools that run or analyse
> HP's firmware, read U602 from your own meter (see [firmware/README.md](firmware/README.md)
> for the reference hashes).

## Which meters

The **03457-66511** main controller (and the later **03457-66531**), both with firmware
**03457-88810** in a 27512 at U602. The early 03457-66501 board has a different ROM layout and
isn't supported.

## Quick start (no HP ROM needed)

Python 3 with the standard library only (`tkinter` for the front panel), and
[LWTOOLS](http://www.lwtools.ca/) `lwasm` 4.25 to build the diagnostic ROM.

```bash
python3 tools/asm.py diag/diag.asm build/diag.bin --checksum     # build the diagnostic ROM
python3 tools/vmeter.py --rom build/diag.bin --prologix          # run it on the virtual meter
```

The virtual meter shows the front panel (`--wide` for the real meter's side-by-side layout),
a virtual input source and a fault-injection tab. With `--prologix` it also listens as a
Prologix GPIB-ETHERNET adapter on 127.0.0.1:1234, so WinGPIB, calxfer or your own scripts can
talk to it. In the diagnostic ROM's `PRESS KEYS` window, **LOCAL** enters HP-IB mode for the
cal backup.

`tools/asm.py` runs `lwasm` directly if it's on the PATH, otherwise through WSL (distribution
from `$HP3457_WSL_DISTRO`).

## The diagnostic ROM (`diag/`, [docs/DIAG_ROM.md](docs/DIAG_ROM.md))

Burn `build/diag.bin` into a 27512 and fit it at U602 in place of the firmware. It loops
through its tests, counting passes, and names each failure on the display with ERR lit:

- ROM checksum; RAM data lines, address lines and every cell (each byte restored)
- cal RAM records checked read-only (`CAL BAD 03`, then each bad record by name)
- NMI tick period and line frequency
- the opto-isolated link to the analog board's 8051: reset, self-test, a 255-byte echo test
  with the error classified (`A/D SILENT`, `SLOW EDGE RX`, `LINK NOISY` ...)
- watchdog timing; the 8291A HP-IB chip
- keyboard (stuck keys, row shorts, the security jumper) and a window naming every key pressed
- display walk (all segments, each position, each annunciator)
- the HP self-test's analog steps, with the meter's own ACAL constants
- errors are logged; at the end of a pass, SHIFT steps through them

**HP-IB mode** (LOCAL in the `PRESS KEYS` window) answers `PEEK` exactly as HP's firmware
does, so **WinGPIB's 3457A cal dump works unchanged** (choose *Cal Ram (old map)*, 64-511),
plus a one-shot `CALDUMP?`. Cal **writes** (`CALEN`/`CALREC`) need **ENT pressed on the
meter**, check every item before writing it, and use HP's own unlock sequence, one item per
cycle. The ROM never writes the cal RAM otherwise.

## Cal backup and restore ([docs/CAL_TRANSFER.md](docs/CAL_TRANSFER.md))

| | |
|---|---|
| **calxfer** ([calxfer/README.md](calxfer/README.md)) | C++ program with a small GUI (FLTK) and a command-line twin, for Windows, Linux and macOS; Prologix Ethernet or USB. Reads through the diagnostic ROM (under a second) or HP's own firmware (224 `PEEK`s), saves, checks and compares backups, writes them back through the diagnostic ROM. |
| `tools/calxfer.py` | The same in Python: `backup`, `restore`, `cycle` (write a changed copy, then the original, and check the result is identical). |
| `tools/calimage.py` | Check and decode a backup file. |

Backup files are WinGPIB's 448 bytes (`$0040-$01FF`) followed by a 72-byte trailer with a
CRC and a label; plain WinGPIB files are read too. Every file is checked record by record
against the firmware's own checksums before it can be written to a meter.

## The emulator ([docs/EMULATOR.md](docs/EMULATOR.md), [docs/VMETER.md](docs/VMETER.md))

| Tool | What |
|---|---|
| `tools/emu6809.py` | MC6809 core (cycle counts checked against lwasm) |
| `tools/emu3457.py` | The main-controller board: RAM with the write-protected cal block and its lock, I/O, watchdog, NMI, 8291A HP-IB, display bus, and a stand-in for the analog board's 8051. Boots HP's firmware through its self-test and ACAL. |
| `tools/vmeter.py` | Virtual meter: front panel, virtual input (`tools/vinput.py`), fault injection (`tools/faultpanel.py`) |
| `tools/prologix_server.py` | Emulated meter behind an emulated Prologix GPIB-ETHERNET adapter |
| `tools/display3457.py` | Display bus decoding ([docs/DISPLAY.md](docs/DISPLAY.md)) |

## Firmware analysis (needs your own HP ROM dump)

| Tool | What |
|---|---|
| `tools/rom_info.py`, `tools/romcompare.py` | Hashes, vectors and strings of an image; compare a dump with the reference |
| `tools/m6809.py` | 6809 disassembler |
| `tools/forth_dict.py`, `tools/decompile.py` | Forth dictionary scan and threaded-code decompiler |
| `tools/forthcall.py` | Run one ROM Forth word on the CPU core |
| `tools/forthpatch.py`, `tools/dispx_patch.py`, `tools/fix_checksum.py` | Patched ROM images and their checksum |
| `tools/coverage.py` | ROM code coverage under emulation |
| `tools/asm.py`, `tools/lwmap.py`, `tools/cyclecheck.py` | lwasm wrapper, labelled PC traces, cycle counts |

```bash
python3 tools/emu3457.py --seconds 8 --profile      # boot HP's firmware in the emulator
python3 tools/vmeter.py --dcv 1.2345 --prologix     # the virtual meter running HP's firmware
python3 tools/decompile.py PEEK                     # decompile a Forth word
```

## Tests

```bash
python3 -m unittest discover -s tests        # about 45 minutes; HP-ROM tests skip without it
python3 -m unittest tests.test_diag_hpib     # just the HP-IB mode and cal transfer (~6 min)
```
calxfer has its own unit tests (`ctest`, see its README).

## Safety

The calibration constants in a 3457A can only be recreated by a full recalibration.

- **Back up first**, and check the backup: calxfer's *Open file* or `calimage.py` should show
  every item valid. (A dump that fails the checks was not read correctly.)
- The cal **backup** only reads. The cal **restore** writes the protected cal RAM: it has been
  proven in the emulator, not yet on a real meter. Try it on the emulator first.
- Anything else that writes to a meter (`POKE`, `SP_POKE`, `SP_CALL`, `CAL`) can destroy the
  constants too. Try it in the emulator first.

Some docs refer to notes (FINDINGS.md, CALIBRATION.md, FREE_SPACE.md) kept in a separate
private research repo.

## Licence

MIT, see [LICENSE](LICENSE). It covers this repository's code and docs only, not HP's firmware.
calxfer downloads and links FLTK (LGPL with a static-linking exception).

Not affiliated with HP, Agilent or Keysight.
