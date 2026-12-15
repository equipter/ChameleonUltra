#!/usr/bin/env python3
"""Verify the LF field encoders in chameleon_lf_encode against a Python mirror
of the firmware decoders/validators. If a format's validator accepts the
encoder output, read<->emulate round-trips and the fields are encoded correctly.

The validators here mirror, bit for bit, the firmware *_validate()/*_frame_valid()
functions in firmware/application/src/rfid/nfctag/lf/protocols/*.c.
"""

import os
import sys
import unittest
from unittest import main

sys.path.insert(0, os.path.dirname(os.path.dirname(os.path.abspath(__file__))))

import chameleon_lf_encode as enc


def _bit(frame, k):
    return (frame[k >> 3] >> (7 - (k & 7))) & 1


def _fbits(frame, start, length):
    v = 0
    for i in range(length):
        v = (v << 1) | _bit(frame, start + i)
    return v


def _crc16(data, poly=0x1021, init=0, refout=False):
    crc = init
    for b in data:
        crc ^= (b << 8)
        for _ in range(8):
            crc = ((crc << 1) ^ poly) & 0xFFFF if (crc & 0x8000) else ((crc << 1) & 0xFFFF)
    if refout:
        r = 0
        for i in range(16):
            if crc & (1 << i):
                r |= 1 << (15 - i)
        crc = r
    return crc


# ----- firmware-mirror validators -----
def val_awid(f):
    if _fbits(f, 0, 8) != 0x01:
        return False
    return all((_bit(f, g) + _bit(f, g + 1) + _bit(f, g + 2) + _bit(f, g + 3)) % 2
               for g in range(8, 96, 4))


def val_gallagher(f):
    if _fbits(f, 0, 16) != 0x7FEA:
        return False
    arr = []
    for i in range(8):
        p = 16 + 9 * i
        v = _fbits(f, p, 8)
        arr.append(v)
        if _bit(f, p + 8) != (0 if (v & 1) else 1):
            return False
    crc = 0x2C
    for v in arr:
        crc ^= v
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if crc & 0x80 else (crc << 1) & 0xFF
    return crc == _fbits(f, 88, 8)


def val_visa2000(f):
    if _fbits(f, 0, 32) != 0x56495332:
        return False
    idv = _fbits(f, 32, 32)
    raw3 = _fbits(f, 64, 32)
    lut = [0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0]
    chk = 0
    par = 0
    for i in range(0, 32, 4):
        nib = (idv >> i) & 0xF
        chk ^= nib
        par |= lut[nib] << (i // 4)
    return (raw3 & 0xF) == (chk & 0xF) and ((raw3 >> 4) & 0xFF) == par


def val_noralsy(f):
    if _fbits(f, 0, 12) != 0xBB0:
        return False
    c1 = 0
    for i in range(32, 72, 4):
        c1 ^= _fbits(f, i, 4)
    c2 = 0
    for i in range(0, 76, 4):
        c2 ^= _fbits(f, i, 4)
    return _fbits(f, 72, 4) == (c1 & 0xF) and _fbits(f, 76, 4) == (c2 & 0xF)


def val_presco(f):
    return _fbits(f, 0, 23) == (0x10D00000 >> 9)


def val_fdxb(f):
    if any(_bit(f, i) for i in range(10)):
        return False
    if not _bit(f, 10):
        return False
    grp = []
    for g in range(13):
        start = 11 + 9 * g
        v = 0
        for b in range(8):
            v = (v << 1) | _bit(f, start + b)
        grp.append(v)
        if not _bit(f, start + 8):
            return False

    def refl8(v):
        r = 0
        for b in range(8):
            if v & (1 << b):
                r |= 1 << (7 - b)
        return r

    crc_rx = refl8(grp[8]) | (refl8(grp[9]) << 8)
    return _crc16(bytes(grp[:8]), 0x1021, 0, refout=True) == crc_rx


def val_gproxii(f):
    if not all(_bit(f, i) for i in range(5)):
        return False
    return not any(_bit(f, i) for i in range(5, 96, 5))


class TestLFEncode(unittest.TestCase):
    def test_awid(self):
        for fmt in (26, 34, 37, 40, 50):
            self.assertTrue(val_awid(enc.awid(fmt, 7, 1234)), f"AWID-{fmt}")

    def test_awid_range(self):
        with self.assertRaises(ValueError):
            enc.awid(26, 999, 1)  # fc too big for 8 bits

    def test_gallagher(self):
        self.assertTrue(val_gallagher(enc.gallagher(0, 9876, 1234, 1)))
        self.assertTrue(val_gallagher(enc.gallagher(15, 0xFFFF, 0xFFFFFF, 15)))

    def test_visa2000(self):
        # PM3's documented example: id 618173 -> 56495332 00096ebd 00000077
        self.assertEqual(enc.visa2000(618173).hex(), "5649533200096ebd00000077")
        self.assertTrue(val_visa2000(enc.visa2000(0xDEADBEEF)))

    def test_noralsy(self):
        self.assertTrue(val_noralsy(enc.noralsy(1337, 2019)))
        self.assertTrue(val_noralsy(enc.noralsy(999999, 2024)))

    def test_presco(self):
        self.assertTrue(val_presco(enc.presco(0x8D1BC100)))

    def test_fdxb(self):
        self.assertTrue(val_fdxb(enc.fdxb(274877906943, 999, 1)))  # max 38-bit national
        self.assertTrue(val_fdxb(enc.fdxb(1, 36, 1, 0, 0)))
        with self.assertRaises(ValueError):
            enc.fdxb(1 << 38, 1)  # national code out of range

    def test_gproxii(self):
        self.assertTrue(val_gproxii(enc.gproxii(141, 26, 123, 1337)))
        self.assertTrue(val_gproxii(enc.gproxii(141, 36, 123, 55555)))
        self.assertTrue(val_gproxii(enc.gproxii(141, 40, 123, 5556667)))

    def test_destron_shape(self):
        # Destron's on-air frame is PM3-authoritative (Manchester polarity is a
        # documented firmware read caveat); just assert the preamble + size here.
        frame = enc.destron([0x12, 0x34, 0x56, 0x78, 0x7F])
        self.assertEqual(len(frame), 12)
        self.assertEqual(_fbits(frame, 0, 16), 0xAAE2)
        with self.assertRaises(ValueError):
            enc.destron([0x80, 0, 0, 0, 0])  # 8-bit byte rejected


if __name__ == "__main__":
    main()
