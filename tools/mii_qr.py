#!/usr/bin/env python3
"""SM3DL-nx: a Mii QR code's bytes to mii.cfsd (the Mii's 0x60 bytes of store data).

Usage: mii_qr.py <key hex> <qr.bin | photo.jpg/png> mii.cfsd

The QR code holds 112 bytes: an 8-byte nonce, 0x58 bytes encrypted with AES-CCM and a 16-byte tag.
The key is the 3DS's Mii QR key (key slot 0x31's normal key, from your own console); it is not part
of this repository. A photo of the code is read with zxing-cpp and Pillow when they are installed.
Needs pycryptodome. Copy mii.cfsd to sdmc:/switch/sm3dl/: saved files without an owner Mii take it.
"""
import sys

def crc16(d):
    c = 0
    for b in d:
        c ^= b << 8
        for _ in range(8):
            c = ((c << 1) ^ 0x1021) & 0xFFFF if c & 0x8000 else (c << 1) & 0xFFFF
    return c

def main():
    if len(sys.argv) != 4:
        sys.exit(__doc__)
    key = bytes.fromhex(sys.argv[1])
    src = sys.argv[2]
    if src.lower().endswith((".jpg", ".jpeg", ".png")):
        import zxingcpp
        from PIL import Image, ImageOps
        im = ImageOps.exif_transpose(Image.open(src)).convert("L")
        found = [bytes(r.bytes) for r in zxingcpp.read_barcodes(im) if len(bytes(r.bytes)) == 112]
        if not found:
            sys.exit("no 112-byte QR code found in the picture")
        q = found[0]
    else:
        q = open(src, "rb").read()
    if len(q) != 112:
        sys.exit("a Mii QR code holds 112 bytes, this has %d" % len(q))
    from Crypto.Cipher import AES
    nonce = q[:8]
    pt = AES.new(key, AES.MODE_CCM, nonce=nonce + bytes(4), mac_len=16).decrypt(q[8:0x60])
    mii = pt[:12] + nonce + pt[12:]
    if crc16(mii[:0x5E]) != int.from_bytes(mii[0x5E:], "big"):
        sys.exit("the checksum does not match: wrong key, or not a Mii QR code")
    open(sys.argv[3], "wb").write(mii)
    print("wrote %s: Mii \"%s\"" % (sys.argv[3], mii[0x1A:0x2E].decode("utf-16-le").split("\0")[0]))

if __name__ == "__main__":
    main()
