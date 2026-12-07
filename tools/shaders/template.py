#!/usr/bin/env python3
"""SM3DL-nx: the shader template, the game's fragment configurations sealed so they open only with the game.

A fragment configuration record (tools/shaders/fsgen.py: "PFS1", key, 45 {register, value} pairs, w-buffer flag)
holds the PICA registers that choose what the fragment pipeline does: texture unit setup, the combiner stages'
sources, operands, functions and scales, the alpha test, which lighting tables are read and how. No colours, no
tables, no code: the shader made from it is this repository's pica_fsh.glsl with those settings as constants. A
release attaches them as shader-template.sealed, so a player's computer can build the shader pack (the shaders
already compiled for the Switch) from them and the console starts with every known shader ready.

    template.py make  <out.sealed> --extract <dir> <records.bin>...   merge, check (guard) and seal
    template.py open  <in.sealed>  --extract <dir> <out records.bin>  check and open (make_sd.py does this)
    template.py guard <records.bin or .sealed> --extract <dir>        the checks alone

--extract is the folder with the player's code.bin and romfs.bin (tools/extract_3ds.py). The seal's key is a hash of
code.bin's contents (not of its published SHA-256), so the template opens only with the game. Sealed with the
standard library alone: a SHA-256 counter-mode key stream and an HMAC-SHA-256 tag.

The guard, run before a template is made and again when one is opened: every record has the expected form and only
registers from the list below, and no run of 48 bytes or more of the template is also in code.bin or romfs.bin
(every 32-byte window of the records against the game files at a 16-byte step: a shared run of 47 bytes or more
always covers one aligned window).
"""
import hashlib
import hmac
import os
import struct
import sys

MAGIC = b'SM3DLST1'
REC = 0x31534650   # "PFS1"
PAIRS = 45
# the configuration registers a record may hold (GPUREG_*): texture units, combiner stages 0-5 (source, operand,
# combine, scale), the combiner buffer, the alpha test, the lights' configurations, the lighting setup and its
# tables' inputs, absolute flags and scales, the light permutation
ALLOWED = {0x080, 0x083, 0x08F,
           0x0C0, 0x0C1, 0x0C2, 0x0C4, 0x0C8, 0x0C9, 0x0CA, 0x0CC, 0x0D0, 0x0D1, 0x0D2, 0x0D4,
           0x0D8, 0x0D9, 0x0DA, 0x0DC, 0x0E0, 0x0F0, 0x0F1, 0x0F2, 0x0F4, 0x0F8, 0x0F9, 0x0FA, 0x0FC, 0x104,
           0x149, 0x159, 0x169, 0x179, 0x189, 0x199, 0x1A9, 0x1B9,
           0x1C2, 0x1C3, 0x1C4, 0x1C6, 0x1D0, 0x1D1, 0x1D2, 0x1D9}
WINDOW, STEP = 32, 16


def die(msg):
    sys.exit('template: ' + msg)


def parse(data):
    """records by key; refuses anything that is not exactly a list of records of the expected form"""
    out, pos = {}, 0
    while pos < len(data):
        if pos + 16 > len(data):
            die('a record is cut short at %d' % pos)
        magic, lo, hi, n = struct.unpack_from('<4I', data, pos)
        if magic != REC or n != PAIRS:
            die('not a fragment configuration record at %d' % pos)
        end = pos + 16 + 8 * n + 4
        if end > len(data):
            die('a record is cut short at %d' % pos)
        regs = [struct.unpack_from('<2I', data, pos + 16 + 8 * k)[0] for k in range(n)]
        bad = [r for r in regs if r not in ALLOWED]
        if bad:
            die('record %016x holds register %03X, which is not a configuration register' % (lo | hi << 32, bad[0]))
        wbuf = struct.unpack_from('<I', data, end - 4)[0]
        if wbuf > 1:
            die('record %016x: w-buffer flag %d' % (lo | hi << 32, wbuf))
        out.setdefault(lo | hi << 32, data[pos:end])
        pos = end
    return out


def join(records):
    return b''.join(records[k] for k in sorted(records))


def game_files(extract):
    paths = [os.path.join(extract, n) for n in ('code.bin', 'romfs.bin')]
    for p in paths:
        if not os.path.isfile(p):
            die('%s is missing (--extract: the folder tools/extract_3ds.py wrote)' % p)
    return paths


def guard(plain, extract):
    """no run of 48 bytes of the records in the game's files"""
    windows = set()
    for i in range(len(plain) - WINDOW + 1):
        w = plain[i:i + WINDOW]
        if len(set(w)) > 4:   # not runs of zeros or one repeated value, which any file has
            windows.add(w)
    hits = 0
    for p in game_files(extract):
        with open(p, 'rb') as f:
            buf = b''   # always starts at a multiple of STEP in the file
            while True:
                block = f.read(1 << 24)
                buf += block
                i = 0
                while i + WINDOW <= len(buf):
                    if buf[i:i + WINDOW] in windows:
                        hits += 1
                    i += STEP
                if not block:
                    break
                buf = buf[i:]
    if hits:
        die('%d windows of the records are also in the game\'s files: not made' % hits)


def key_of(extract):
    h = hashlib.sha256(b'SM3DL-nx shader template 1\0')
    with open(os.path.join(extract, 'code.bin'), 'rb') as f:
        h.update(f.read())
    return h.digest()


def stream(key, data):
    out = bytearray(len(data))
    for i in range(0, len(data), 32):
        ks = hashlib.sha256(key + struct.pack('<Q', i // 32)).digest()
        chunk = data[i:i + 32]
        out[i:i + len(chunk)] = bytes(a ^ b for a, b in zip(chunk, ks))
    return bytes(out)


def seal(plain, extract):
    k = key_of(extract)
    enc, mac = hashlib.sha256(k + b'enc').digest(), hashlib.sha256(k + b'mac').digest()
    body = stream(enc, plain)
    head = MAGIC + struct.pack('<II', len(parse(plain)), len(plain))
    return head + body + hmac.new(mac, head + body, hashlib.sha256).digest()


def unseal(sealed, extract):
    if sealed[:8] != MAGIC or len(sealed) < 16 + 32:
        die('not a shader template')
    count, size = struct.unpack_from('<II', sealed, 8)
    if len(sealed) != 16 + size + 32:
        die('the template is cut short or damaged')
    k = key_of(extract)
    enc, mac = hashlib.sha256(k + b'enc').digest(), hashlib.sha256(k + b'mac').digest()
    if not hmac.compare_digest(hmac.new(mac, sealed[:16 + size], hashlib.sha256).digest(), sealed[16 + size:]):
        die('the template does not open with this game (or it is damaged)')
    plain = stream(enc, sealed[16:16 + size])
    if len(parse(plain)) != count:
        die('the template\'s record count does not match')
    return plain


def main():
    a = sys.argv[1:]
    if '--extract' not in a or len(a) < 4:
        die(__doc__.split('\n\n')[2])
    i = a.index('--extract')
    extract = a[i + 1]
    a = a[:i] + a[i + 2:]
    cmd = a[0]
    if cmd == 'make':
        records = {}
        for p in a[2:]:
            for k, r in parse(open(p, 'rb').read()).items():
                records.setdefault(k, r)
        plain = join(records)
        guard(plain, extract)
        open(a[1], 'wb').write(seal(plain, extract))
        print('%s: %d configurations, checked and sealed' % (a[1], len(records)))
    elif cmd == 'open':
        plain = unseal(open(a[1], 'rb').read(), extract)
        guard(plain, extract)
        open(a[2], 'wb').write(plain)
        print('%s: %d configurations' % (a[2], len(parse(plain))))
    elif cmd == 'guard':
        data = open(a[1], 'rb').read()
        plain = unseal(data, extract) if data[:8] == MAGIC else data
        records = parse(plain)
        guard(plain, extract)
        print('%d configurations: only configuration registers, nothing from the game\'s files' % len(records))
    else:
        die('make, open or guard')


if __name__ == '__main__':
    main()
