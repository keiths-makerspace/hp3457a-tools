"""Diagnostic ROM HP-IB mode (LOCAL in the PRESS KEYS window): the read-only cal backup of
docs/CAL_TRANSFER.md, driven from the emulated bus controller.

Run:  python -m unittest tests.test_diag_hpib -v      (~3 min; skipped if lwasm isn't available)
"""
import os
import sys
import tempfile
import time
import unittest
import zlib

HERE = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(HERE, "..", "tools"))
SRC = os.path.join(HERE, "..", "diag", "diag.asm")

from asm import have_lwasm  # noqa: E402

LOCAL = (2, 0)


def hp_format(v):
    """HP's PEEK reply for the signed 16-bit value v, as the HP ROM gives it in emulation:
    ' 13.344000E+03', '-23.219000E+03', ' 242.00000E+00', ' 0.0000000E+00'."""
    d = str(abs(v))
    if len(d) <= 3:
        ip, fp, e = d, "", "00"
    else:
        ip, fp, e = d[:-3], d[-3:], "03"
    return ("-" if v < 0 else " ") + ip + "." + (fp + "0" * 8)[:8 - len(ip)] + "E+" + e + "\r\n"


class TestHpFormat(unittest.TestCase):
    def test_matches_the_hp_rom(self):
        """Replies of the HP ROM's PEEK, recorded from the emulator (CAL_TRANSFER.md)."""
        self.assertEqual(hp_format(-23219), "-23.219000E+03\r\n")
        self.assertEqual(hp_format(13344), " 13.344000E+03\r\n")
        self.assertEqual(hp_format(242), " 242.00000E+00\r\n")
        self.assertEqual(hp_format(0), " 0.0000000E+00\r\n")


class Booted:
    """Boot the diagnostic ROM once per class, enter HP-IB mode, keep a snapshot."""

    @classmethod
    def setUpClass(cls):
        """Boot once, enter HP-IB mode, keep a snapshot; each test starts from it."""
        import display3457
        from asm import build
        from coverage import make_valid
        from emu3457 import Board
        cls.bin = build(SRC, os.path.join(tempfile.mkdtemp(), "diag.bin"), checksum=True)["bin"]
        cls.b = b = Board(cls.bin)
        make_valid(b.mem)
        b.io_log = []
        cls.dec, cls.lcd = display3457.attach(b)
        b.power_on()
        b.run(seconds=30, until=lambda bd: cls.text() == "PRESS KEYS  ")
        b.run(seconds=0.5)
        b.press_key(*LOCAL)
        b.run(seconds=1.5)
        cls.entered = cls.text()
        cls.snap = b.snapshot()
        cls.cal = bytes(b.mem[0x40:0x200])

    @classmethod
    def text(cls):
        return cls.lcd.history[-1][1] if cls.lcd.history else ""


@unittest.skipUnless(have_lwasm(), "lwasm not available (see CLAUDE.md)")
class TestHpibMode(Booted, unittest.TestCase):
    def setUp(self):
        self.b.restore(self.snap)
        self.b.io_log = []

    def query(self, q):
        return self.b.hpib_query(q).decode()

    def test_enters_with_local_at_the_default_address(self):
        self.assertEqual(self.entered, "HPIB ADRS 22")
        self.assertEqual(self.b.gpib.adr_raw, [22, 0x60])           # listener+talker on at 22

    def test_id(self):
        self.assertEqual(self.query("ID?"), "HP3457A DIAG 1\r\n")
        self.assertTrue(self.b.gpib.out[-1][1])                     # EOI on the LF
        self.assertFalse(any(e for _, e in self.b.gpib.out[:-1]))

    def test_peek_format_and_values(self):
        vals = [0, 5, 242, 999, 1000, 13344, 32767, -1, -7239, -23219, -32768]
        for i, v in enumerate(vals):
            a = 0x1000 + 2 * i
            self.b.mem[a], self.b.mem[a + 1] = (v & 0xFFFF) >> 8, v & 0xFF
        for i, v in enumerate(vals):
            self.assertEqual(self.query("PEEK %d" % (0x1000 + 2 * i)), hp_format(v), v)
        self.b.mem[0x1001], self.b.mem[0x1002] = 0x12, 0x34
        self.assertEqual(self.query("PEEK %d" % 0x1001), hp_format(0x1234))   # odd address

    def test_peek_refused_ranges_and_never_calreq(self):
        for a in (0x0366, 0x0368, 0x0370):
            self.b.mem[a] = self.b.mem[a + 1] = 0x5A                  # a security code
        for q in ("PEEK 0", "PEEK 48", "PEEK 63", "PEEK 869", "PEEK 870", "PEEK 880",
                  "PEEK 32768", "PEEK 99999", "PEEK -2", "PEEK", "PEEK X"):
            self.assertEqual(self.query(q), hp_format(0), q)
        self.assertEqual(self.query("PEEK -0"), hp_format(0))
        self.assertEqual(self.query("PEEK 64"), hp_format(self._cell(0x40)))
        io = {a for _, _, _, a, _ in self.b.io_log}
        self.assertFalse(io & set(range(0x30, 0x38)))               # never CALREQ
        self.assertFalse(io & set(range(0x00, 0x20)))               # no UART traffic here
        self.assertLessEqual(io, set(range(0x20, 0x28)) | {0x38, 0x3A, 0x3C})

    def _cell(self, a):
        v = self.b.mem[a] << 8 | self.b.mem[a + 1]
        return v - 0x10000 if v & 0x8000 else v

    def test_wingpib_backup_sequence(self):
        """What WinGPIB's CalRam3457.vb sends: TRIG 4, ten PEEK 64, then PEEK 64..510 in
        steps of 2. Its parse (VB Val, then the low 16 bits, high byte first) rebuilds the
        448 bytes of cal RAM exactly."""
        b = self.b
        b.hpib_write("TRIG 4")
        for _ in range(10):
            self.query("PEEK 64")
        img = bytearray()
        for a in range(64, 512, 2):
            v = int(round(float(self.query("PEEK %d" % a)))) & 0xFFFF
            img += bytes((v >> 8, v & 0xFF))
        self.assertEqual(bytes(img), self.cal)
        self.assertEqual(bytes(b.mem[0x40:0x200]), self.cal)        # read only

    def test_caldump(self):
        r = self.query("CALDUMP?")
        self.assertTrue(r.endswith("\r\n"))
        hexpart, crc = r[:-2].split(",")
        self.assertEqual(len(hexpart), 896)
        self.assertEqual(bytes.fromhex(hexpart), self.cal)
        self.assertEqual(int(crc, 16), zlib.crc32(self.cal))
        self.assertEqual(len(crc), 8)
        self.assertTrue(self.b.gpib.out[-1][1])                     # EOI on the LF

    def test_lower_case_separators_and_unknown(self):
        self.assertEqual(self.query("trig 4;peek 64"), hp_format(self._cell(0x40)))
        self.b.hpib_write("RESET")                                  # unknown: no reply
        self.assertEqual(self.b.hpib_read(seconds=0.3), b"")
        self.assertEqual(self.query("  ID?"), "HP3457A DIAG 1\r\n")  # leading spaces

    def test_status_byte_mav(self):
        """WinGPIB serial-polls for MAV ($10) before reading, as HP's firmware sets it."""
        g = self.b.gpib
        self.assertEqual(g.host_spoll(), 0)                         # nothing waiting
        self.b.hpib_write("TRIG 4")
        self.assertEqual(g.host_spoll(), 0)                         # no reply to TRIG
        self.b.hpib_write("PEEK 64")
        self.assertEqual(g.host_spoll(), 0x10)                      # reply waiting
        self.assertEqual(self.b.hpib_read().decode(), hp_format(self._cell(0x40)))
        self.assertEqual(g.host_spoll(), 0)                         # read: MAV off
        self.b.hpib_write("CALDUMP?")                               # the CRC takes ~0.1 s,
        self.b.run(seconds=0.3)                                     # then MAV comes on
        self.assertEqual(g.host_spoll(), 0x10)
        self.b.hpib_read()
        self.assertEqual(g.host_spoll(), 0)

    def test_device_clear_drops_the_reply(self):
        g = self.b.gpib
        self.b.hpib_write("PEEK 64")
        g.host_clear()
        self.b.run(seconds=0.1)
        self.assertEqual(g.host_spoll(), 0)
        self.assertEqual(self.b.hpib_read(seconds=0.3), b"")
        self.assertFalse(g.dac_hold)                                # the bus isn't held
        self.assertEqual(self.query("PEEK 64"), hp_format(self._cell(0x40)))

    def test_new_command_drops_an_unsent_reply(self):
        self.b.hpib_write("PEEK 64")
        self.assertEqual(self.query("ID?"), "HP3457A DIAG 1\r\n")

    def test_local_leaves_and_the_pass_goes_on(self):
        b = self.b
        b.run(seconds=0.3)                                          # LOCAL released long ago
        b.press_key(*LOCAL)
        b.run(seconds=3)
        texts = [t for _, t, _ in self.lcd.history[-40:]]
        self.assertIn("HPIB OFF    ", texts)
        self.assertIn("DISPLAY TEST", texts[texts.index("HPIB OFF    "):])
        self.assertEqual(b.gpib.adr_raw, [0x60, 0x60])              # off the bus again
        self.assertEqual(bytes(b.mem[0x40:0x200]), self.cal)

    def test_other_keys_do_nothing(self):
        n = len(self.lcd.history)                                   # (not part of the snapshot)
        self.b.press_key(5, 3)                                      # ENT
        self.b.press_key(2, 1)                                      # SHIFT
        self.b.run(seconds=0.5)
        self.assertEqual(self.lcd.history[n:], [])                  # display unchanged
        self.assertEqual(self.query("ID?"), "HP3457A DIAG 1\r\n")

    def test_watchdog_kept_kicked(self):
        """No reset while it waits, answers, and computes the CRC."""
        n = len(self.b.resets)
        self.query("CALDUMP?")
        self.b.run(seconds=2)
        self.assertEqual(len(self.b.resets), n)


ENT = (5, 3)


def rec_with(img, a, size, delta):
    """The record at a with its first byte changed by delta and the checksum fixed."""
    r = bytearray(img[a:a + size])
    r[0] = (r[0] + delta) & 0xFF
    r[-1] = (~sum(r[:-1])) & 0xFF
    return bytes(r)


@unittest.skipUnless(have_lwasm(), "lwasm not available (see CLAUDE.md)")
class TestCalWrite(Booted, unittest.TestCase):
    """CALEN / CALREC / CALDIS: cal writes through the watchdog-reset unlock cycle
    (PROPOSAL for a meter; here only in the emulator)."""

    def setUp(self):
        self.b.restore(self.snap)
        self.b.io_log = []
        self.b.protect = (0x0040, 0x01FF)

    def query(self, q, seconds=3.0):
        return self.b.hpib_query(q, seconds=seconds).decode()

    def enable(self, key=ENT):
        b = self.b
        b.hpib_write("CALEN 1")
        b.run(seconds=0.5)
        shown = self.text()
        b.press_key(*key)
        return shown, b.hpib_read().decode()

    def calrec(self, a, data):
        return self.query("CALREC %d,%s" % (a, data.hex().upper()), seconds=6.0)

    def calreq_reads(self):
        return [x for x in self.b.io_log if 0x30 <= x[3] <= 0x37]

    def test_refused_without_calen(self):
        a = 0x0056
        self.assertEqual(self.calrec(a, rec_with(self.cal, a - 0x40, 11, 1)), "-1\r\n")
        self.assertEqual(bytes(self.b.mem[0x40:0x200]), self.cal)
        self.assertEqual(self.calreq_reads(), [])

    def test_calen_needs_ent(self):
        shown, r = self.enable(key=(2, 1))                          # SHIFT: no
        self.assertEqual((shown, r), ("LOAD 01 REC?", "0\r\n"))
        self.assertEqual(self.calrec(0x56, rec_with(self.cal, 0x16, 11, 1)), "-1\r\n")
        shown, r = self.enable()
        self.assertEqual((shown, r), ("LOAD 01 REC?", "1\r\n"))
        self.assertEqual(self.text(), "CAL WRITE ON")

    def test_write_a_record_and_back(self):
        b = self.b
        self.enable()
        a = 0x0056                                                  # DCV 3 V
        new = rec_with(self.cal, a - 0x40, 11, 1)
        n = len(b.resets)
        self.assertEqual(self.calrec(a, new), "0\r\n")
        self.assertEqual(len(b.resets), n + 1)                      # one unlock cycle
        self.assertEqual(bytes(b.mem[a:a + 11]), new)
        exp = bytearray(self.cal)
        exp[a - 0x40:a - 0x40 + 11] = new
        self.assertEqual(bytes(b.mem[0x40:0x200]), bytes(exp))      # only that record, and
        self.assertEqual(len(self.calreq_reads()), 1)               # $01FD put back
        self.assertEqual(b.blocked_writes, 1)                       # the closed-lock probe
        self.assertEqual(self.calrec(a, self.cal[a - 0x40:a - 0x40 + 11]), "0\r\n")
        self.assertEqual(bytes(b.mem[0x40:0x200]), self.cal)        # back to the original
        r = self.query("CALDUMP?")
        self.assertEqual(bytes.fromhex(r.split(",")[0]), self.cal)
        self.assertEqual(self.query("CALDIS"), "0\r\n")
        self.assertEqual(self.text(), "HPIB ADRS 22")

    def test_equal_item_is_not_written(self):
        self.enable()
        n = len(self.b.resets)
        self.assertEqual(self.calrec(0x0040, self.cal[0:11]), "0\r\n")
        self.assertEqual(len(self.b.resets), n)                     # no cycle at all
        self.assertEqual(self.calreq_reads(), [])

    def test_invalid_items_refused(self):
        b = self.b
        self.enable()
        n = len(b.resets)
        bad = bytearray(rec_with(self.cal, 0x16, 11, 1))
        bad[-1] ^= 1
        for q, want in ((("CALREC %d,%s" % (0x56, bytes(bad).hex())), "-3"),     # checksum
                        ("CALREC 87,%s" % self.cal[0x17:0x22].hex(), "-2"),       # not an item
                        ("CALREC 86,%s" % self.cal[0x16:0x20].hex(), "-2"),       # too short
                        ("CALREC 509,00", "-2"),                                  # the probe
                        ("CALREC 395,0102030405060708", "-3"),                    # complement
                        ("CALREC 86,0G", "-2"), ("CALREC 86", "-2"), ("CALREC X,00", "-2")):
            self.assertEqual(self.query(q), want + "\r\n", q)
        self.assertEqual(len(b.resets), n)
        self.assertEqual(bytes(b.mem[0x40:0x200]), self.cal)
        self.assertEqual(self.calreq_reads(), [])

    def test_pair_and_calnum(self):
        b = self.b
        self.enable()
        g = bytes((1, 2, 3, 4)) + bytes(x ^ 0xFF for x in (1, 2, 3, 4))
        self.assertEqual(self.calrec(0x018B, g), "0\r\n")
        self.assertEqual(bytes(b.mem[0x018B:0x0193]), g)
        self.assertEqual(self.calrec(0x0193, bytes((5, 0xFA))), "0\r\n")
        self.assertEqual(self.calrec(0x01FE, bytes((0x12, 0x34))), "0\r\n")
        self.assertEqual(b.peek16(0x01FE), 0x1234)
        self.assertEqual(b.mem[0x01FD], self.cal[0x01FD - 0x40])    # probe untouched

    def test_lock_that_wont_open(self):
        b = self.b
        self.enable()
        b.power_on_lock = 1 << 40                                    # CALREQ ignored
        # the 8291A is set up again after the failure, so the controller addresses it to
        # talk afterwards (as calxfer's poll-then-read does)
        b.hpib_write("CALREC %d,%s" % (0x56, rec_with(self.cal, 0x16, 11, 1).hex()))
        b.run(seconds=4)
        self.assertEqual(b.gpib.host_spoll(), 0x10)
        self.assertEqual(b.hpib_read().decode(), "-4\r\n")
        self.assertEqual(bytes(b.mem[0x40:0x200]), self.cal)
        self.assertIn("CAL WR FAIL ", [t for _, t, _ in self.lcd.history[-6:]])
        self.assertEqual(self.text(), "HPIB ADRS 22")               # set up again, writes off
        self.assertEqual(self.calrec(0x56, rec_with(self.cal, 0x16, 11, 1)), "-1\r\n")

    def test_lock_that_wont_close(self):
        b = self.b
        self.enable()
        b.protect = None                                            # no protection at all
        self.assertEqual(self.calrec(0x56, rec_with(self.cal, 0x16, 11, 1)), "-6\r\n")
        self.assertEqual(b.mem[0x01FD], self.cal[0x01FD - 0x40])    # probe put back
        self.assertEqual(self.calrec(0x56, self.cal[0x16:0x21]), "-1\r\n")   # writes off

    def test_power_cut_in_the_cycle(self):
        """Power fails while the CPU waits for the watchdog: nothing is written, and the
        meter comes up in HP-IB mode reporting the failure (the power-on lock holds)."""
        b = self.b
        self.enable()
        b.hpib_write("CALREC %d,%s" % (0x56, rec_with(self.cal, 0x16, 11, 1).hex()))
        b.run(seconds=0.2)                                           # in the spin
        b.power_cycle(1.0)
        b.run(seconds=3)
        self.assertEqual(bytes(b.mem[0x40:0x200]), self.cal)
        self.assertIn("CAL WR FAIL ", [t for _, t, _ in self.lcd.history[-8:]])
        self.assertEqual(b.hpib_read().decode(), "-4\r\n")

    def test_random_signature_at_power_on(self):
        """A stale signature with no valid item behind it never reaches CALREQ."""
        from coverage import make_valid
        from emu3457 import Board
        b = Board(self.bin)
        make_valid(b.mem)
        b.mem[0x02F7:0x02FB] = bytes((0xC3, 0xA5, 0x5A, 0x3C))
        b.mem[0x02B0:0x02B3] = bytes((0x00, 0x56, 11))            # an item that won't check
        b.io_log = []
        b.power_on()
        b.run(seconds=4)
        self.assertFalse([x for x in b.io_log if 0x30 <= x[3] <= 0x37])
        self.assertEqual(bytes(b.mem[0x40:0x200]), self.cal)


@unittest.skipUnless(have_lwasm(), "lwasm not available (see CLAUDE.md)")
class TestCalxferCycle(unittest.TestCase):
    """tools/calxfer.py against the emulated meter behind the emulated Prologix (TCP), with
    ENT pressed on the meter when it asks: backup, write a changed copy, write the original
    back, and the final read is byte-identical."""

    def test_cycle(self):
        import threading
        import calxfer
        import display3457
        from asm import build
        from prologix_server import PrologixAdapter, prepare_board, serve
        rom = build(SRC, os.path.join(tempfile.mkdtemp(), "diag.bin"), checksum=True)["bin"]
        b = prepare_board(rom, None, True, None)
        dec, lcd = display3457.attach(b)
        b.power_on()
        b.run(seconds=30, until=lambda bd: lcd.history and lcd.history[-1][1] == "PRESS KEYS  ")
        b.run(seconds=0.5)
        b.press_key(*LOCAL)
        b.run(seconds=1.5)
        cal0 = bytes(b.mem[0x40:0x200])
        port, stop, seen = [], [], [None]

        def hook():                     # the person at the meter: ENT 0.5 s after "LOAD", 0.2 s
            t = lcd.history[-1][1] if lcd.history else ""
            if not t.startswith("LOAD"):
                seen[0] = None
                b.keys.discard(ENT)
                return
            if seen[0] is None:
                seen[0] = b.cpu.cycles
            dt = b.cpu.cycles - seen[0]
            if 1000000 <= dt < 1400000:
                b.keys.add(ENT)
            else:
                b.keys.discard(ENT)
        th = threading.Thread(target=serve, args=(PrologixAdapter(b, 22), "127.0.0.1", 0),
                              kwargs=dict(realtime=False, log=lambda m: None,
                                          ready=port.append, hook=hook, stop=lambda: stop),
                              daemon=True)
        th.start()
        while not port:
            time.sleep(0.05)
        # first a session as WinGPIB leaves the adapter: an extra LF after every EOI reply
        # (++eot_enable 1, ++eot_char 10). calxfer must set the adapter up again itself.
        import socket
        with socket.create_connection(("127.0.0.1", port[0])) as s:
            s.sendall(b"++eot_enable 1\n++eot_char 10\n")
            time.sleep(0.3)
        out = []
        try:
            with self.assertRaises(SystemExit) as cm:
                self._run(calxfer, port[0], out)
            self.assertEqual(cm.exception.code, 0, "\n".join(out))
        finally:
            stop.append(1)
            th.join(5)
        self.assertEqual(bytes(b.mem[0x40:0x200]), cal0)
        self.assertTrue(any("IDENTICAL" in line for line in out), out)

    @staticmethod
    def _run(calxfer, port, out):
        import builtins
        real = builtins.print
        builtins.print = lambda *a, **k: out.append(" ".join(str(x) for x in a))
        try:
            calxfer.main(["cycle", "--port", str(port)])
        finally:
            builtins.print = real


@unittest.skipUnless(have_lwasm(), "lwasm not available (see CLAUDE.md)")
class TestHpibAddress(unittest.TestCase):
    """The meter's own address from battery RAM ($0359, copy $035A, complement $035B)."""

    @classmethod
    def setUpClass(cls):
        from asm import build
        cls.bin = build(SRC, os.path.join(tempfile.mkdtemp(), "diag.bin"), checksum=True)["bin"]

    def shown(self, a, copy, comp):
        import display3457
        from coverage import make_valid
        from emu3457 import Board
        b = Board(self.bin)
        make_valid(b.mem)
        b.mem[0x0359], b.mem[0x035A], b.mem[0x035B] = a, copy, comp
        dec, lcd = display3457.attach(b)
        b.power_on()
        b.run(seconds=30, until=lambda bd: lcd.history and lcd.history[-1][1] == "PRESS KEYS  ")
        b.run(seconds=0.5)
        b.press_key(*LOCAL)
        b.run(seconds=1.5)
        return lcd.history[-1][1], b.gpib.adr_raw[0]

    def test_valid_address_used(self):
        self.assertEqual(self.shown(9, 9, 0xF6), ("HPIB ADRS 09", 9))

    def test_bad_copy_or_talk_only_gives_22(self):
        self.assertEqual(self.shown(9, 8, 0xF6), ("HPIB ADRS 22", 22))
        self.assertEqual(self.shown(31, 31, 0xE0), ("HPIB ADRS 22", 22))


if __name__ == "__main__":
    unittest.main()
