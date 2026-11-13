#!/usr/bin/env python3
"""SM3DL-nx: makes sys_0004009B00010202.romfs (the system Mii Data title the game reads its Mii
resources from) out of your own CFL_Res.dat, for when you have that file but not the title's dump.

The output is what runtime/os/hle_fs_cfg.c serves for the title: 0x1000 bytes of header space, then a
RomFS level 3 with one file, CFL_Res.dat, in the root directory (one-bucket hash tables, so no name
hashing is needed). The file is Nintendo system data: keep it on your SD card, never in the repository.

Usage: mii_romfs.py <CFL_Res.dat> <sys_0004009B00010202.romfs>
"""
import struct
import sys


def build(data, name='CFL_Res.dat'):
    nm = name.encode('utf-16le')
    hdr = 0x28
    dir_hash = hdr                      # one bucket: the root directory at 0
    dir_meta = dir_hash + 4
    root = struct.pack('<6I', 0, 0xFFFFFFFF, 0xFFFFFFFF, 0, 0xFFFFFFFF, 0)   # parent, sibling, child, first file, hash next, name length
    file_hash = dir_meta + len(root)
    file_meta = file_hash + 4
    fent = struct.pack('<IIQQII', 0, 0xFFFFFFFF, 0, len(data), 0xFFFFFFFF, len(nm)) + nm
    fent += b'\0' * (-len(fent) % 4)
    data_off = (file_meta + len(fent) + 0xF) & ~0xF
    head = struct.pack('<10I', hdr, dir_hash, 4, dir_meta, len(root), file_hash, 4, file_meta, len(fent), data_off)
    body = head + struct.pack('<I', 0) + root + struct.pack('<I', 0) + fent
    body += b'\0' * (data_off - len(body))
    return b'\0' * 0x1000 + body + data


if __name__ == '__main__':
    if len(sys.argv) != 3:
        raise SystemExit(__doc__)
    out = build(open(sys.argv[1], 'rb').read())
    open(sys.argv[2], 'wb').write(out)
    print('%s: %d bytes' % (sys.argv[2], len(out)))
