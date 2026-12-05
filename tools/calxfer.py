#!/usr/bin/env python3
"""Cal-RAM backup and restore through the diagnostic ROM's HP-IB mode, over a Prologix
GPIB-ETHERNET adapter (or tools/prologix_server.py / vmeter.py --prologix).

On the meter: diagnostic ROM, LOCAL in the PRESS KEYS window ("HPIB ADRS 22").

  calxfer.py backup  OUT.bin                 CALDUMP? (CRC-checked) -> 448-byte WinGPIB-format file
  calxfer.py restore IN.bin [--calnum keep]  write the items that differ; ENT on the meter allows it
  calxfer.py cycle                           backup, write a copy with one record changed, verify,
                                             write the original back, verify it is byte-identical

Options: --host 127.0.0.1 --port 1234 --addr 22

RESTORE WRITES THE PROTECTED CAL RAM. It is a PROPOSAL (docs/CAL_TRANSFER.md): use it on the
emulator until Keith has reviewed it for a real meter. Only valid items are sent (the file is
checked first, the ROM checks each item again), one unlock cycle per item, nothing written
where the meter already agrees. CALNUM: the image's + 1 (default, so the change shows) or
--calnum keep. The unreferenced bytes ($0128-$0132, $0180-$018A, $0195-$01FC) are not written,
and $01FD (the lock probe) is left as it is; they are reported if they differ.
"""
import argparse
import socket
import sys
import time
import zlib

import calimage

CALNUM_ADDR = 0x01FE


def items():
    """Every writable item: (name, address, length). Records include their checksum byte."""
    out = [(n, a, s) for n, a, s in calimage.records()]
    out += [("global K", 0x018B, 8), ("trim", 0x0193, 2)]
    return sorted(out, key=lambda r: r[1])


class Meter:
    """The diagnostic ROM in HP-IB mode behind a Prologix adapter."""

    def __init__(self, host="127.0.0.1", port=1234, addr=22, timeout=10.0, log=print):
        self.s = socket.create_connection((host, port), timeout=timeout)
        self.f = self.s.makefile("rb")
        self.log = log
        # every adapter setting this relies on: the adapter keeps the last program's (WinGPIB
        # turns on ++eot_enable 1 / ++eot_char 10: an extra LF after every reply with EOI)
        for c in ("++mode 1", "++auto 0", "++eoi 1", "++eos 0", "++eot_enable 0",
                  "++read_tmo_ms 500", "++addr %d" % addr):
            self.send(c)
        self._discard()

    def _discard(self, quiet=0.2):
        """Throw away anything a previous program left unread."""
        self.s.settimeout(quiet)
        try:
            while self.s.recv(4096):
                pass
        except socket.timeout:
            pass
        finally:
            self.s.settimeout(10.0)

    def send(self, line):
        self.s.sendall(line.encode() + b"\n")

    def query(self, cmd, wait=10.0):
        """Send a command, serial-poll until MAV ($10), read one reply (as WinGPIB does)."""
        self.send(cmd)
        t0 = time.time()
        while True:
            self.send("++spoll")
            line = b""
            while not line.strip():                 # skip a stray empty line
                line = self.f.readline()
            st = int(line)
            if st & 0x10:
                break
            if time.time() - t0 > wait:
                raise TimeoutError("%s: no reply (status byte %d)" % (cmd, st))
            time.sleep(0.02)
        self.send("++read eoi")
        return self.f.readline().decode().strip()

    def ident(self):
        return self.query("ID?")

    def caldump(self):
        """$0040-$01FF as a 512-byte image addressed from 0, CRC-checked."""
        r = self.query("CALDUMP?")
        hexpart, crc = r.split(",")
        data = bytes.fromhex(hexpart)
        if len(data) != 448 or zlib.crc32(data) != int(crc, 16):
            raise IOError("CALDUMP? reply damaged (length %d, CRC mismatch)" % len(data))
        return bytes(0x40) + data

    def close(self):
        self.s.close()


def diff_items(cur, img):
    return [(n, a, s) for n, a, s in items() if cur[a:a + s] != img[a:a + s]]


def restore(m, img, calnum="plus1", log=print):
    """Write the items of img (512 bytes from 0) that differ from the meter. Returns the
    expected image (with the CALNUM written)."""
    rows, problems = calimage.validate(img)
    if problems:
        raise ValueError("image refused:\n  " + "\n  ".join(problems))
    cur = m.caldump()
    todo = diff_items(cur, img)
    want = bytearray(img)
    want[0x01FD] = cur[0x01FD]                              # the probe byte isn't written
    for a in [*range(0x0128, 0x0133), *range(0x0180, 0x018B), *range(0x0195, 0x01FD)]:
        want[a] = cur[a]                                    # nor the unreferenced bytes
    if not todo:
        log("meter already holds these cal records: nothing written")
        want[CALNUM_ADDR:CALNUM_ADDR + 2] = cur[CALNUM_ADDR:CALNUM_ADDR + 2]
        return bytes(want)
    n = img[CALNUM_ADDR] << 8 | img[CALNUM_ADDR + 1]
    if calnum == "plus1":
        n = (n + 1) & 0xFFFF
    want[CALNUM_ADDR], want[CALNUM_ADDR + 1] = n >> 8, n & 0xFF
    writes = todo + ([("CALNUM", CALNUM_ADDR, 2)]
                     if want[CALNUM_ADDR:CALNUM_ADDR + 2] != cur[CALNUM_ADDR:CALNUM_ADDR + 2] else [])
    log("%d item(s) differ: %s" % (len(todo), ", ".join(nm for nm, _, _ in todo)))
    log("press ENT on the meter to allow the write (any other key refuses) ...")
    if m.query("CALEN %d" % len(writes), wait=40) != "1":
        raise PermissionError("refused on the meter (or no key in 30 s): nothing written")
    try:
        for name, a, s in writes:
            r = m.query("CALREC %d,%s" % (a, bytes(want[a:a + s]).hex().upper()), wait=5)
            log("  %-14s $%04X  %s" % (name, a, "ok" if r == "0" else "ERROR " + r))
            if r != "0":
                raise IOError("CALREC %s ($%04X) failed: %s" % (name, a, r))
    finally:
        m.query("CALDIS")
    got = m.caldump()
    bad = [hex(a) for a in range(0x40, 0x200) if got[a] != want[a]]
    if bad:
        raise IOError("read back differs at " + " ".join(bad))
    log("read back: matches")
    return bytes(want)


def modified_copy(img):
    """img with the DCV 3V front offset one count higher, its checksum fixed."""
    b = bytearray(img)
    a = next(a for n, a, s in calimage.records() if n == "DCV 3V")
    v = int.from_bytes(b[a + 6:a + 9], "big") + 1
    b[a + 6:a + 9] = (v & 0xFFFFFF).to_bytes(3, "big")
    b[a + 10] = calimage.checksum(b[a:a + 11])
    return bytes(b)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=["backup", "restore", "cycle"])
    ap.add_argument("file", nargs="?")
    ap.add_argument("--host", default="127.0.0.1")
    ap.add_argument("--port", type=int, default=1234)
    ap.add_argument("--addr", type=int, default=22)
    ap.add_argument("--calnum", choices=["plus1", "keep"], default="plus1")
    a = ap.parse_args(argv)
    m = Meter(a.host, a.port, a.addr)
    who = m.ident()
    print("meter:", who)
    if not who.startswith("HP3457A DIAG"):
        sys.exit("not the diagnostic ROM in HP-IB mode (LOCAL in the PRESS KEYS window)")
    if a.cmd == "backup":
        img = m.caldump()
        open(a.file, "wb").write(img[0x40:])
        print("saved %s (448 bytes)" % a.file)
        print(calimage.summary(img).splitlines()[-1])
    elif a.cmd == "restore":
        restore(m, calimage.load(a.file), a.calnum)
    else:
        orig = m.caldump()
        print("1. backup taken; CALNUM %d" % (orig[0x1FE] << 8 | orig[0x1FF]))
        print("2. writing a copy with DCV 3V changed")
        restore(m, modified_copy(orig), "keep")
        print("3. writing the original back")
        restore(m, orig, "keep")
        final = m.caldump()
        same = final[0x40:] == orig[0x40:]
        print("4. final read: %s" % ("IDENTICAL to the first backup (all 448 bytes)" if same
                                     else "DIFFERS from the first backup"))
        sys.exit(0 if same else 1)
    m.close()


if __name__ == "__main__":
    main()
