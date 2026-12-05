# calxfer: HP 3457A cal RAM backup and restore

A small program (GUI and command line) that saves and restores the calibration constants of an
HP 3457A through a **Prologix GPIB adapter** (Ethernet or USB). Windows 10/11, Linux, macOS.

- **Backup** works with the meter's own firmware (224 `PEEK`s, as WinGPIB does, about a minute)
  or with the **diagnostic ROM** in HP-IB mode (one `CALDUMP?`, under a second). The diagnostic
  ROM also works when the meter's A/D link is dead and HP's firmware won't answer.
- **Restore** needs the diagnostic ROM: the meter asks for **ENT** on its front panel before
  anything is written, writes one item per unlock cycle, and the program reads everything back.

> **Restore writes the meter's protected cal RAM. It is proven in the emulator only.** Until it
> has been tried on a real meter, keep it to the emulator, and always keep your backup files.
> The cal constants can't be recreated without a full recalibration.

## On the meter (diagnostic ROM)
In the `PRESS KEYS` window, press **LOCAL**: the display shows `HPIB ADRS 22` (the meter's own
address). LOCAL again leaves HP-IB mode.

## The window
1. Choose the adapter (Ethernet: host and port 1234; USB: the serial port, e.g. `COM3` or
   `/dev/ttyUSB0`), the meter's GPIB address, and **Connect**. The status line says whether
   it found the diagnostic ROM (read and write) or HP's firmware (read only).
2. **Read from meter**, then **Save as...**: the file is WinGPIB's 448 bytes plus a 72-byte
   trailer with a checksum, the time, and the *File label* (e.g. the serial number).
3. **Open file...** shows every item (33 records, two complement pairs, CALNUM), checked as the
   meter's firmware checks them, and how each compares with the meter. WinGPIB files (no
   trailer) open too; the status line says there is no file checksum.
4. **Write file to meter...** (diagnostic ROM only, after reading the meter) lists the items
   that will change and asks for confirmation; then press **ENT** on the meter when it shows
   `LOAD nn REC?`. CALNUM becomes the file's + 1 so the change shows, unless *Keep the file's
   CALNUM* is ticked.

A backup file can also be given on the command line: `calxfer backup.bin`.

## Command line
```
calxfer-cli check   FILE                            check a backup file
calxfer-cli backup  FILE  [link] [--label TEXT]     read the meter, save FILE with a trailer
calxfer-cli restore FILE  [link] [--keep-calnum]    write what differs (ENT on the meter)
calxfer-cli cycle         [link]                    write a changed copy, then the original
                                                    back; checks the end result is identical
link: --host 127.0.0.1 --port 1234  |  --serial COM3     and  --addr 22
```

## Building
Needs CMake 3.20+ and a C++17 compiler. FLTK 1.4.5 is downloaded and built with the project
(static: the program needs nothing installed); `-DCALXFER_SYSTEM_FLTK=ON` uses an installed one.

```
cmake -S . -B build
cmake --build build --config Release
ctest --test-dir build -C Release          # unit tests (no meter needed)
```
- **Windows**: Visual Studio 2022 or later (Desktop C++). Output in `build/Release/`.
- **Linux**: `sudo apt install cmake g++ libx11-dev libxext-dev libxft-dev libxinerama-dev
  libxcursor-dev libxrender-dev libxfixes-dev libfontconfig1-dev`. Serial ports need the
  `dialout` group.
- **macOS**: Xcode command line tools and CMake; `calxfer.app` is built.

## Trying it without a meter
`hp3457a-tools` includes the emulator: run the diagnostic ROM in the virtual meter with its
Prologix emulation, press LOCAL in the `PRESS KEYS` window, then connect to 127.0.0.1:1234:
```
python3 tools/vmeter.py --rom build/diag.bin --prologix
```

## File format (`docs/CAL_TRANSFER.md` section 5.1)
| Offset | Bytes | Contents |
|---|---|---|
| 0 | 448 | cal RAM `$0040-$01FF`, exactly as WinGPIB saves it |
| 448 | 8 | `3457CAL` + NUL |
| 456 | 1 | trailer version (1) |
| 457 | 1 | flags: 1 = read through the diagnostic ROM, 2 = through HP's firmware |
| 458 | 2 | trailer length, big-endian (72) |
| 460 | 4 | CRC-32 (zlib) of bytes 0-447, big-endian |
| 464 | 20 | UTC time written, `yyyy-mm-ddThh:mm:ssZ` |
| 484 | 32 | label, NUL-padded |
| 516 | 4 | CRC-32 of bytes 448-515, big-endian |

448 bytes exactly: a WinGPIB file, read without a file checksum. Anything else is refused.
