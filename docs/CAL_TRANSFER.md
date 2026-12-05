# Cal backup and restore from the diagnostic ROM: requirements and proposal

**Status (2026-12-05): the read-only backup (section 6 step 1) is built and proven in the
emulator: docs/DIAG_ROM.md "HP-IB mode". Everything else is requirements and design for review. Restore writes the
protected cal RAM, so per CLAUDE.md it is a proposal: nothing runs on a meter until Keith has
reviewed it.** Background: docs/CALIBRATION.md (cal RAM layout, HP's unlock sequence, the
earlier CALLOAD design for a patched HP ROM, whose safeguards this reuses).

## 1. Why the diagnostic ROM
A meter whose A/D link is dead (the faulty one) doesn't respond normally on HP-IB with HP's
firmware, so its cal constants can't be saved with WinGPIB. The diagnostic ROM doesn't need the
link and already drives the 8291A (stage 7). So the diagnostic ROM becomes the product: it
backs up and restores cal RAM. Patching the HP ROM (CALIBRATION.md section 6) stays as a later,
secondary route.

## 2. Requirements (decided with Keith)
| # | Requirement |
|---|---|
| R1 | **WinGPIB stays the backup tool** for anyone who has it. It works unchanged against a meter running the diagnostic ROM. (A write-cal option in WinGPIB is a maybe for later.) |
| R2 | **A small C++ program** reads and writes cal through a Prologix adapter. |
| R3 | **Very simple GUI**, one code base building on **Windows 11, Linux and macOS** (Windows 10 if it comes free). |
| R4 | **Same backup file as WinGPIB**: 448 bytes, `$0040-$01FF`, big-endian 16-bit cells in address order. |
| R5 | The C++ program **appends a trailer with a checksum** to every backup it writes. |
| R6 | On reading, the trailer is **detected automatically**: present → its CRC must match; absent (a WinGPIB file) → loaded without one, and the GUI says so. |
| R7 | **Before any write**, a check routine confirms the file is complete, the right format and compatible: size, trailer CRC if present, every record checksum, and the complement pairs. |
| R8 | **Backup comes first** and is read-only. **Restore** follows, only after this proposal is reviewed. |

## 3. What WinGPIB does (from its source, CalRam3457.vb, read 2026-12-05)
- Sends `TRIG 4` (trigger hold), then 10 throw-away `PEEK 64` queries, then
  `PEEK 64`, `PEEK 66` … `PEEK 510` (224 queries).
- Parses each reply as a **signed decimal** integer (negative values such as `-7239` are
  handled) and splits it into two bytes, high byte first.
- Writes `Documents\WinGPIBdata\3457ACalram_yyyy-MM-dd_HH-mm-ss.bin`: the raw bytes, no header,
  no checksum.
- Other range choices: `20480-22527` (`$5000-$57FF`, which is ROM on this firmware) or a custom
  range within 0-32767.
- No `ID?`, no setup commands, no restore code. Interfaces: VISA, Prologix serial/Ethernet and
  others; the terminator handling lives in Formtest.vb (not read in full).

## 4. Diagnostic ROM side
### 4.1 HP-IB mode
- **Entered with LOCAL** in the `PRESS KEYS` window (decided 2026-12-05: LOCAL/remote is the key
  that belongs to HP-IB), rather than answering at any time: a pass takes 18-38 s, longer than a
  PC's timeout. The display shows `HPIB ADRS 22`; LOCAL again leaves the mode and the test passes
  resume. Entering the mode also proves the LOCAL key works, since the window no longer names it.
- **Address**: the meter's own HP-IB address from battery RAM if it reads back valid, else 22
  **(verify where HP keeps it)**. A dead battery gives random settings (e.g. `ADDRESS=251`), so
  fall back to 22 and show it.
- Listener and talker on the 8291A. Commands end in LF or EOI; replies end in CR LF with EOI, as
  HP's firmware does **(verify HP's terminator in the emulator)**.

### 4.2 Commands
| Command | Reply / effect | Writes cal? |
|---|---|---|
| `TRIG 4` (any `TRIG`) | Accepted, ignored (WinGPIB sends it) | no |
| `PEEK n` | Signed decimal 16-bit big-endian cell at `n`, as HP's firmware: RAM and ROM. `$0000-$003F` (I/O: a read can clear 8291A status) and the security code `$0366-$0371` are refused, as HP hides the latter. | no |
| `ID?` | `HP3457A DIAG <version>` (tells the C++ tool which ROM it's talking to) | no |
| `CALDUMP?` | `$0040-$01FF` as 896 hex characters, then a CRC-32: one reply instead of 224 | no |
| `CALEN n` | `LOAD nn REC?` on the meter; ENT allows writes (`1`), anything else refuses (`0`) | no |
| `CALREC a,hex` | Writes one item (a record with its checksum, a complement pair, or CALNUM), checked by the ROM first | **yes** |
| `CALDIS` | Writes off | no |

(As built 2026-12-05; replies and error codes in docs/DIAG_ROM.md "Cal writes". The first
design, `CALSTAGE`/`CALCHECK?`/`CALLOAD` with the whole image staged in the meter, was dropped:
see 4.3.)

Hex text instead of binary: binary blocks need escaping on a Prologix and EOI on every byte is
fragile; 900 characters is still well under a second at HP-IB speeds.

### 4.3 Restore: item by item (built and proven in the emulator 2026-12-05; PROPOSAL for a meter)
- **No staging buffer in the meter.** There is no 448-byte block of battery RAM that HP's
  firmware doesn't keep: `$0200-$02FF` is in use by the diagnostic ROM, `$0300-$0764` is firmware
  state, and from `$0765` up is the user's memory (stored states, readings, subprograms). So the
  **PC holds and checks the image**, and sends one item at a time; the **ROM checks each item
  again** (stage 3's table: exact address and length, checksum or complement) before writing.
- **Unlock**: the HP ROM's `w_8B7B` sequence, reproduced: a 32-bit signature in RAM, NMI gate
  shut, spin; the watchdog resets the CPU (~0.52 s); the reset code checks the signature **and the
  item again**, waits ~4 ms, reads CALREQ, probes `$01FD` (put back), writes, kicks OTL (re-lock),
  reads back, probes again. **Proven in the emulator; the real lock's timing is still the biggest
  risk** (verify on the good meter).
- **Item-atomic**: one cycle per item, with all its bytes including the checksum. A power cut
  leaves each item fully old or fully new. Only items that differ are written; an identical image
  costs zero cycles. A full restore is at most 36 cycles, about 20 s.
- **Order** (calxfer.py): the items in address order, CALNUM last.
- **No journal needed**: an interrupted restore is finished by running it again (only the
  differences are written). After a power cut in a cycle the meter comes up in HP-IB mode with
  `CAL WR FAIL` and nothing written for that item.
- **Read-back** of `$0040-$01FF` after the last item; expected 0 differences.
- Not written: `$01FD` (the probe; put back after each probe, so the meter's copy is unchanged)
  and the unreferenced bytes `$0128-$0132`, `$0180-$018A`, `$0195-$01FC`.

### 4.4 Safeguards
1. Every R7 check in the PC program before anything is sent, and each item checked again in the
   ROM: an item HP's firmware would reject is never written.
2. **Authorization (decided 2026-12-05): ENT on the meter.** `CALEN n` shows how many items will
   change (`LOAD 03 REC?`); writes are allowed only after a fresh ENT press on the front panel;
   any other key or 30 s refuses. Physical presence at the meter, no security code needed (HP's
   firmware wants the code or jumper JM621 in KEY; the faulty meter's code is unknown, probably
   the default 3457).
3. **Identity guard**: refuse if more than N records differ, unless forced, so another meter's
   backup isn't loaded by accident (cal RAM holds no serial number).
4. **CALNUM (decided 2026-12-05): image CALNUM + 1**, so the audit trail shows that the cal
   was changed.

## 5. C++ program
**Built 2026-12-05** in `hp3457a-tools/calxfer` (not yet committed there): `calxfer` (FLTK GUI)
and `calxfer-cli`, CMake, FLTK 1.4.5 fetched and linked statically (Windows: one 0.96 MB
`.exe`). Unit tests pass; `calxfer-cli` backup, check, restore and cycle pass end to end
against the emulated meter over TCP. **The GUI tried by Keith on the emulated meter
(2026-12-05): connect, read, save, open and write (ENT on the meter) all worked; then a
WinGPIB (old map) backup, the cal RAM corrupted with the emulator's fault injection, and the
WinGPIB file written back with calxfer: restored.** Found on the way and fixed: calxfer now
sets every Prologix setting it relies on at connect (WinGPIB leaves `++eot_enable 1`, which
put a stray LF after every reply). Linux (WSL
Ubuntu-26.04): builds without warnings; unit tests and calxfer-cli backup/check/cycle/restore
pass against the emulator. macOS: not built yet. `tools/calimage.py` reads the trailer too.

- **Where**: the public `hp3457a-tools` repo (MIT), since it contains no HP code. Before
  anything is pushed there, the usual copyright check of what leaves the machine.
- **Transport**: Prologix **Ethernet and USB** (the USB one is a serial port on every OS).
- **GUI**: FLTK (small, made for simple GUIs, LGPL with a static-link exception), built with
  CMake into one stand-alone executable per OS. Networking: a thin wrapper over BSD sockets /
  Winsock. No other dependencies.
- **Window**: connection (Prologix IP and port, GPIB address, Connect; shows the `ID?` reply);
  *Read cal from meter* → *Save as…*; *Open file* (trailer status, and a table of the 32 records
  plus the two complement items, each pass/fail); *Compare with meter*; *Write cal to meter*
  (greyed out until every check passes; confirm dialog; then read-back).
- Against HP's firmware (a working meter) it can read with PEEK like WinGPIB; writing needs the
  diagnostic ROM.

### 5.1 File format
```
offset 0    448 bytes   cal RAM $0040-$01FF, exactly as WinGPIB writes it
offset 448  trailer:
            8 bytes     magic "3457CAL" + NUL
            1 byte      trailer version (1)
            1 byte      flags (b0: read through the diagnostic ROM, b1: through HP firmware)
            2 bytes     trailer length, big-endian (whole trailer, for later extension)
            4 bytes     CRC-32 (IEEE 802.3) of bytes 0-447, big-endian
            20 bytes    UTC time written, ISO 8601 "yyyy-mm-ddThh:mm:ssZ"
            32 bytes    free text (meter label/serial typed by the user), NUL-padded
            4 bytes     CRC-32 of the trailer up to here, big-endian
```
- Exactly 448 bytes → WinGPIB file, loaded without a file checksum (R6).
- 448 + trailer with the magic → both CRCs must match, else refused.
- Anything else → refused (WinGPIB's 2048-byte range-B dumps are not cal RAM on this ROM).
- `tools/calimage.py` learns the trailer too, so the Python tools keep reading every backup.

## 6. Order of work
1. **Done (2026-12-05)**: diagnostic ROM HP-IB mode, `TRIG`, `PEEK`, `ID?`, `CALDUMP?`
   (read-only). Emulator tests, and WinGPIB against the emulator worked (Keith). Next: the
   **faulty meter's first backup**.
2. C++ program: read, save with trailer, open/check, compare.
3. **Done in the emulator (2026-12-05)**: restore with `CALEN`/`CALREC`/`CALDIS` and
   `tools/calxfer.py` (backup, restore, and a full write-and-write-back cycle), including a power
   cut in the cycle and locks that won't open or close. **For Keith's review before any meter.**
4. Hardware, after review and fresh WinGPIB backups of both meters: on the good meter, an
   identical image (zero writes), then one record changed and restored back.

## 7. Decisions (2026-12-05)
1. HP-IB mode: LOCAL in the `PRESS KEYS` window; LOCAL again to leave.
2. Restore authorization: ENT on the meter after the change count is shown.
3. CALNUM: the image's CALNUM + 1.
4. Prologix Ethernet and USB.
5. The C++ program lives in `hp3457a-tools`.
6. Security code: not needed with ENT; the faulty meter's is unknown (probably the default 3457).

Still to verify in the emulator: where HP's firmware keeps the HP-IB address, and the terminator
it puts on replies.
