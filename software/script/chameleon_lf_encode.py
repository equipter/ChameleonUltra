"""
Field encoders for the raw-frame LF formats added in this fork.

Each function takes the natural card fields and returns the full on-air frame
(MSB-first) exactly as the emulator replays it and as the firmware decoders
validate it. Ported from the Proxmark3 client encoders; every encoder in this
module is checked against a Python mirror of the firmware validators in
tests/test_lf_encode.py, so read<->emulate round-trips.

Formats with a known field encoding: AWID, Gallagher, Visa2000, Noralsy,
Presco, FDX-B, Guard gProxII, Destron. Securakey (96-bit) and Nedap have no
public field encoder, so those stay raw-frame only (lf raw econfig / their
econfig --raw).
"""


# ---------------------------------------------------------------- bit helpers
def _num_to_bits(n, length):            # MSB first
    return [(n >> (length - 1 - i)) & 1 for i in range(length)]


def _num_to_bits_lsbf(n, length):       # LSB first
    return [(n >> i) & 1 for i in range(length)]


def _bits_to_num(bits):                 # MSB first
    v = 0
    for b in bits:
        v = (v << 1) | (b & 1)
    return v


def _pack_msb(bits):
    out = bytearray((len(bits) + 7) // 8)
    for i, b in enumerate(bits):
        if b & 1:
            out[i >> 3] |= 0x80 >> (i & 7)
    return bytes(out)


def _get_parity(bits, type_):           # EVEN=0, ODD=1 (mirror of PM3 GetParity)
    return (sum(bits) % 2) ^ type_


def _wiegand_add_parity(source):        # even-prefix + data + odd-suffix
    half = len(source) // 2
    return [_get_parity(source[:half], 0)] + list(source) + [_get_parity(source[half:], 1)]


def _add_parity_groups(src, p_len, p_type):
    """Mirror of PM3 addParity. p_type: 1=odd data parity, 2=marker 1, 3=marker 0."""
    dest = []
    for word in range(0, len(src), p_len - 1):
        grp = src[word:word + p_len - 1]
        dest.extend(grp)
        if p_type == 3:
            dest.append(0)
        elif p_type == 2:
            dest.append(1)
        else:  # odd parity: make the whole p_len group have odd popcount
            dest.append(0 if (sum(grp) % 2) else 1)
    return dest


def _dec2bcd(n):
    out = 0
    shift = 0
    while n:
        out |= (n % 10) << shift
        shift += 4
        n //= 10
    return out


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


def _oddparity8(b):
    return bin(b & 0xFF).count("1") & 1


# -------------------------------------------------------------------- AWID
AWID_FORMATS = {26: (8, 16), 34: (8, 24), 37: (13, 18), 40: (6, 32), 50: (16, 32)}


def awid(fmtlen, fc, cn):
    if fmtlen not in AWID_FORMATS:
        raise ValueError(f"AWID format length must be one of {sorted(AWID_FORMATS)}")
    fcb, cnb = AWID_FORMATS[fmtlen]
    if fc >= (1 << fcb):
        raise ValueError(f"facility code too large for {fmtlen}-bit AWID (max {(1 << fcb) - 1})")
    if cn >= (1 << cnb):
        raise ValueError(f"card number too large for {fmtlen}-bit AWID (max {(1 << cnb) - 1})")
    bits = _num_to_bits(0x01, 8)  # preamble 00000001
    pre = _num_to_bits(fmtlen, 8)
    pre += _wiegand_add_parity(_num_to_bits(fc, fcb) + _num_to_bits(cn, cnb))
    pre += [0] * (66 - len(pre))
    bits += _add_parity_groups(pre, 4, 1)  # 66 -> 88 bits
    return _pack_msb(bits)


# ---------------------------------------------------------------- Gallagher
_GALLAGHER_LUT = [
    0xa3, 0xb0, 0x80, 0xc6, 0xb2, 0xf4, 0x5c, 0x6c, 0x81, 0xf1, 0xbb, 0xeb, 0x55, 0x67, 0x3c, 0x05,
    0x1a, 0x0e, 0x61, 0xf6, 0x22, 0xce, 0xaa, 0x8f, 0xbd, 0x3b, 0x1f, 0x5e, 0x44, 0x04, 0x51, 0x2e,
    0x4d, 0x9a, 0x84, 0xea, 0xf8, 0x66, 0x74, 0x29, 0x7f, 0x70, 0xd8, 0x31, 0x7a, 0x6d, 0xa4, 0x00,
    0x82, 0xb9, 0x5f, 0xb4, 0x16, 0xab, 0xff, 0xc2, 0x39, 0xdc, 0x19, 0x65, 0x57, 0x7c, 0x20, 0xfa,
    0x5a, 0x49, 0x13, 0xd0, 0xfb, 0xa8, 0x91, 0x73, 0xb1, 0x33, 0x18, 0xbe, 0x21, 0x72, 0x48, 0xb6,
    0xdb, 0xa0, 0x5d, 0xcc, 0xe6, 0x17, 0x27, 0xe5, 0xd4, 0x53, 0x42, 0xf3, 0xdd, 0x7b, 0x24, 0xac,
    0x2b, 0x58, 0x1e, 0xa7, 0xe7, 0x86, 0x40, 0xd3, 0x98, 0x97, 0x71, 0xcb, 0x3a, 0x0f, 0x01, 0x9b,
    0x6e, 0x1b, 0xfc, 0x34, 0xa6, 0xda, 0x07, 0x0c, 0xae, 0x37, 0xca, 0x54, 0xfd, 0x26, 0xfe, 0x0a,
    0x45, 0xa2, 0x2a, 0xc4, 0x12, 0x0d, 0xf5, 0x4f, 0x69, 0xe0, 0x8a, 0x77, 0x60, 0x3f, 0x99, 0x95,
    0xd2, 0x38, 0x36, 0x62, 0xb7, 0x32, 0x7e, 0x79, 0xc0, 0x46, 0x93, 0x2f, 0xa5, 0xba, 0x5b, 0xaf,
    0x52, 0x1d, 0xc3, 0x75, 0xcf, 0xd6, 0x4c, 0x83, 0xe8, 0x3d, 0x30, 0x4e, 0xbc, 0x08, 0x2d, 0x09,
    0x06, 0xd9, 0x25, 0x9e, 0x89, 0xf2, 0x96, 0x88, 0xc1, 0x8c, 0x94, 0x0b, 0x28, 0xf0, 0x47, 0x63,
    0xd5, 0xb3, 0x68, 0x56, 0x9c, 0xf9, 0x6f, 0x41, 0x50, 0x85, 0x8b, 0x9d, 0x59, 0xbf, 0x9f, 0xe2,
    0x8e, 0x6a, 0x11, 0x23, 0xa1, 0xcd, 0xb5, 0x7d, 0xc7, 0xa9, 0xc8, 0xef, 0xdf, 0x02, 0xb8, 0x03,
    0x6b, 0x35, 0x3e, 0x2c, 0x76, 0xc9, 0xde, 0x1c, 0x4b, 0xd1, 0xed, 0x14, 0xc5, 0xad, 0xe9, 0x64,
    0x4a, 0xec, 0x8d, 0xf7, 0x10, 0x43, 0x78, 0x15, 0x87, 0xe4, 0xd7, 0x92, 0xe1, 0xee, 0xe3, 0x90]


def gallagher(rc, fc, cn, il):
    if rc > 0xF or il > 0xF:
        raise ValueError("region code and issue level are 4-bit values (0-15)")
    if fc > 0xFFFF:
        raise ValueError("facility code is a 16-bit value (0-65535)")
    if cn > 0xFFFFFF:
        raise ValueError("card number is a 24-bit value (0-16777215)")
    eb = [0] * 8
    eb[0] = (cn & 0xffffff) >> 16
    eb[1] = (fc & 0xfff) >> 4
    eb[2] = (cn & 0x7ff) >> 3
    eb[3] = ((cn & 0x7) << 5) | ((rc & 0xf) << 1)
    eb[4] = (cn & 0xffff) >> 11
    eb[5] = (fc & 0xffff) >> 12
    eb[6] = 0
    eb[7] = ((fc & 0xf) << 4) | (il & 0xf)
    for _ in range(2):
        eb = [_GALLAGHER_LUT[x] for x in eb]
    # CRC-8/Cardx: poly 0x07 init 0x2C
    crc = 0x2C
    for byte in eb:
        crc ^= byte
        for _ in range(8):
            crc = ((crc << 1) ^ 0x07) & 0xFF if (crc & 0x80) else ((crc << 1) & 0xFF)
    bits = _num_to_bits(0x7FEA, 16)
    for byte in eb:
        bits += _num_to_bits(byte, 8)
        bits.append(0 if (byte & 1) else 1)  # marker = !(byte & 1)
    bits += _num_to_bits(crc, 8)
    return _pack_msb(bits)


# ---------------------------------------------------------------- Visa2000
def _visa_parity(idv):
    lut = [0, 1, 1, 0, 1, 0, 0, 1, 1, 0, 0, 1, 0, 1, 1, 0]
    par = 0
    for i in range(8):
        par = (par << 1) | lut[(idv >> (28 - i * 4)) & 0xF]
    return par


def _visa_chksum(idv):
    chk = 0
    for i in range(0, 32, 4):
        chk ^= (idv >> i) & 0xF
    return chk & 0xF


def visa2000(idv):
    if idv > 0xFFFFFFFF:
        raise ValueError("Visa2000 id is a 32-bit value")
    block3 = (_visa_parity(idv) << 4) | _visa_chksum(idv)
    bits = _num_to_bits(0x56495332, 32) + _num_to_bits(idv, 32) + _num_to_bits(block3, 32)
    return _pack_msb(bits)


# ---------------------------------------------------------------- Noralsy
def _noralsy_chk(bits, length):
    s = 0
    for i in range(0, length, 4):
        s ^= _bits_to_num(bits[i:i + 4])
    return s & 0xF


def noralsy(idv, year):
    bits = _num_to_bits(0xBB0214FF, 32) + [0] * 64
    idb = _dec2bcd(idv)
    yb = _dec2bcd(year) & 0xFF
    bits[32:44] = _num_to_bits((idb & 0xFFF0000) >> 16, 12)
    bits[44:52] = _num_to_bits(yb, 8)
    bits[52:56] = _num_to_bits(0, 4)
    bits[56:64] = _num_to_bits((idb & 0x000FF00) >> 8, 8)
    bits[64:72] = _num_to_bits(idb & 0x00000FF, 8)
    bits[72:76] = _num_to_bits(_noralsy_chk(bits[32:], 40), 4)
    bits[76:80] = _num_to_bits(_noralsy_chk(bits, 76), 4)
    return _pack_msb(bits)


# ---------------------------------------------------------------- Presco
def presco(fullcode):
    if fullcode > 0xFFFFFFFF:
        raise ValueError("Presco fullcode is a 32-bit value")
    bits = (_num_to_bits(0x10D00000, 32) + _num_to_bits(0, 32) +
            _num_to_bits(0, 32) + _num_to_bits(fullcode, 32))
    return _pack_msb(bits)


# ---------------------------------------------------------------- FDX-B
def fdxb(national, country, is_animal=1, is_extended=0, extended=0):
    if national >= (1 << 38):
        raise ValueError("FDX-B national code is a 38-bit value")
    if country > 1023:
        raise ValueError("FDX-B country code is a 10-bit value (0-1023)")
    bits = [1] * 128
    bits[0:10] = [0] * 10
    bits[10] = 1
    bits[66:73] = _num_to_bits_lsbf(0, 7)
    bits[74:81] = _num_to_bits_lsbf(0, 7)
    bits[81] = is_animal & 1
    bits[65] = is_extended & 1
    bits[11:19] = _num_to_bits_lsbf(national & 0xFF, 8)
    bits[20:28] = _num_to_bits_lsbf((national >> 8) & 0xFF, 8)
    bits[29:37] = _num_to_bits_lsbf((national >> 16) & 0xFF, 8)
    bits[38:46] = _num_to_bits_lsbf((national >> 24) & 0xFF, 8)
    bits[47:53] = _num_to_bits_lsbf((national >> 32) & 0x3F, 6)
    bits[53:55] = _num_to_bits_lsbf(country & 0x3, 2)
    bits[56:64] = _num_to_bits_lsbf((country >> 2) & 0xFF, 8)
    raw = bytes(_bits_to_num(bits[11 + i * 9:11 + i * 9 + 8]) for i in range(8))
    crc = _crc16(raw, 0x1021, 0, refout=True)
    bits[83:91] = _num_to_bits_lsbf(crc & 0xFF, 8)
    bits[92:100] = _num_to_bits_lsbf((crc >> 8) & 0xFF, 8)
    bits[101:109] = _num_to_bits_lsbf(extended & 0xFF, 8)
    bits[110:118] = _num_to_bits_lsbf((extended >> 8) & 0xFF, 8)
    bits[119:127] = _num_to_bits_lsbf((extended >> 16) & 0xFF, 8)
    return _pack_msb(bits)


# ---------------------------------------------------------------- Guard gProxII
GPROXII_FORMATS = (26, 32, 36, 40)


def gproxii(xorkey, fmtlen, fc, cn):
    if fmtlen not in GPROXII_FORMATS:
        raise ValueError(f"gProxII format length must be one of {GPROXII_FORMATS}")
    if not 0 <= xorkey <= 0xFF:
        raise ValueError("gProxII xor key is an 8-bit value (0-255)")
    if fmtlen == 36:
        pre = _wiegand_add_parity(_num_to_bits(fc & 0x3FFF, 14) + _num_to_bits(cn & 0xFFFFF, 20))
    elif fmtlen == 40:
        pre = _wiegand_add_parity(_num_to_bits(fc & 0xFF, 8) + _num_to_bits(cn & 0x3FFFFFFF, 30))
    elif fmtlen == 32:
        pre = []
    else:  # 26
        pre = _wiegand_add_parity(_num_to_bits(fc & 0xFF, 8) + _num_to_bits(cn & 0xFFFF, 16))
    pre += [0] * (96 - len(pre))
    rawbytes = [0] * 12
    rawbytes[0] = xorkey
    rawbytes[1] = (fmtlen << 2) & 0xFF
    rawbytes[2] = 1
    rawbytes[3] = 0
    for i in range(5):
        rawbytes[i + 4] = _bits_to_num(pre[i * 8:i * 8 + 8])
    for i in range(1, 12):
        rawbytes[i] ^= xorkey
    prebits = []
    for i in range(12):
        prebits += _num_to_bits_lsbf(rawbytes[i], 8)
    guard = [1, 1, 1, 1, 1, 0] + _add_parity_groups(prebits[:72], 5, 3)
    return _pack_msb(guard)


# ---------------------------------------------------------------- Destron
def destron(uid5):
    if len(uid5) != 5:
        raise ValueError("Destron UID must be exactly 5 bytes")
    for b in uid5:
        if b & 0x80:
            raise ValueError("each Destron UID byte holds 7 bits (00-7F)")
    data_ex = [0] * (12 + 24)
    for i in range(5):
        data_ex[i + 1] = (~(uid5[i] | (_oddparity8(uid5[i]) << 7))) & 0xFF
    blocks = []
    for i in range(3):
        datain = (data_ex[i * 2] << 8) + data_ex[i * 2 + 1]
        out = 0
        for k in range(16):
            b = (datain >> (15 - k)) & 1
            out |= 1 << (((15 - k) * 2) + b)
        blocks.append(out & 0xFFFFFFFF)
    blocks[0] = (blocks[0] & 0xFFFF) | 0xAAE20000
    return b"".join(x.to_bytes(4, "big") for x in blocks)
