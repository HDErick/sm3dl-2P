#!/usr/bin/env python3
"""texpack.py <pack folder> <out .pak> [--max 1024]: turns a Citra/Azahar custom texture pack for
SM3DL (USA, 0004000000054000; files tex1_{w}x{h}_{hash}_{format}_mip0.png) into one file the port
reads: every image flipped to the port's row order, at most --max pixels on a side, with mipmaps,
block-compressed (BC1 when opaque, BC3 with alpha) and indexed by the hashes in the file names.

The port looks textures up by Citra's original hash, CityHash64 of the texture's bytes as they are
in memory; packs also carry each texture under Citra's newer hash (of the decoded texels), which
the port never asks for. Both names are indexed; identical images are stored once.

File layout (little endian):
  "SM3DTEX1", u32 count, u32 0
  count x {u64 hash, u16 w, u16 h, u16 orig_w, u16 orig_h, u8 orig_fmt, u8 bc (1 or 3),
           u8 levels, u8 0, u32 offset, u32 size, u32 0}    sorted by hash, 32 bytes each
  data: per image, its levels from the largest, each as 4x4 blocks row by row
Needs Pillow and numpy. The pack and the .pak are not part of this repository.
"""
import glob, hashlib, os, re, struct, sys
import numpy as np
from PIL import Image

NAME = re.compile(r'tex1_(\d+)x(\d+)_([0-9A-Fa-f]{16})_(\d+)(?:_mip0)?\.png$')


def to565(c):   # c: (..., 3) float 0-255 -> u16
    c = np.clip(np.rint(c), 0, 255).astype(np.uint32)
    return ((c[..., 0] >> 3) << 11) | ((c[..., 1] >> 2) << 5) | (c[..., 2] >> 3)


def from565(v):
    r = (v >> 11) & 31; g = (v >> 5) & 63; b = v & 31
    return np.stack([(r << 3) | (r >> 2), (g << 2) | (g >> 4), (b << 3) | (b >> 2)], -1).astype(np.float32)


def blocks(img):   # (H, W, C) -> (N, 16, C), rows of blocks top to bottom
    h, w, c = img.shape
    return img.reshape(h // 4, 4, w // 4, 4, c).transpose(0, 2, 1, 3, 4).reshape(-1, 16, c)


def bc1_color(px):   # px (N, 16, 3) float -> (N,) u64 colour blocks, 4-colour mode
    mean = px.mean(1, keepdims=True)
    d = px - mean
    cov = np.einsum('nki,nkj->nij', d, d)
    axis = np.ones((px.shape[0], 3), np.float32)
    for _ in range(8):   # power iteration: the main direction of the block's colours
        axis = np.einsum('nij,nj->ni', cov, axis)
        axis /= np.maximum(np.linalg.norm(axis, axis=1, keepdims=True), 1e-6)
    t = np.einsum('nki,ni->nk', d, axis)
    lo = mean[:, 0] + axis * t.min(1, keepdims=True)
    hi = mean[:, 0] + axis * t.max(1, keepdims=True)
    c0 = to565(hi); c1 = to565(lo)
    swap = c0 < c1
    c0, c1 = np.where(swap, c1, c0), np.where(swap, c0, c1)
    p0 = from565(c0); p1 = from565(c1)
    pal = np.stack([p0, p1, (2 * p0 + p1) / 3, (p0 + 2 * p1) / 3], 1)   # (N, 4, 3)
    dist = ((px[:, :, None, :] - pal[:, None, :, :]) ** 2).sum(-1)    # (N, 16, 4)
    idx = dist.argmin(-1).astype(np.uint64)
    idx = np.where((c0 == c1)[:, None], 0, idx)
    bits = (idx << (2 * np.arange(16, dtype=np.uint64))).sum(1, dtype=np.uint64)
    return c0.astype(np.uint64) | (c1.astype(np.uint64) << 16) | (bits << 32)


def bc3_alpha(a):   # a (N, 16) float -> (N,) u64 alpha blocks, 8-level mode
    a0 = np.rint(a.max(1)).astype(np.int64); a1 = np.rint(a.min(1)).astype(np.int64)
    lv = np.stack([a0, a1] + [((7 - k) * a0 + k * a1) // 7 for k in range(1, 7)], 1).astype(np.float32)
    idx = np.abs(a[:, :, None] - lv[:, None, :]).argmin(-1).astype(np.uint64)
    idx = np.where((a0 == a1)[:, None], 0, idx)
    bits = (idx << (3 * np.arange(16, dtype=np.uint64))).sum(1, dtype=np.uint64)
    return a0.astype(np.uint64) | (a1.astype(np.uint64) << 8) | (bits << 16)


def encode(img, bc):   # img (H, W, 4) uint8, H and W multiples of 4
    b = blocks(img.astype(np.float32))
    col = bc1_color(b[:, :, :3])
    if bc == 1:
        return col.astype('<u8').tobytes()
    alpha = bc3_alpha(b[:, :, 3])
    return np.stack([alpha, col], 1).astype('<u8').tobytes()


def main():
    args = sys.argv[1:]
    cap = 1024
    if '--max' in args:
        k = args.index('--max'); cap = int(args[k + 1]); del args[k:k + 2]
    src, out = args
    files = sorted(glob.glob(os.path.join(src, '**', '*.png'), recursive=True))
    entries, data, done = [], bytearray(), {}
    for n, path in enumerate(files):
        m = NAME.search(os.path.basename(path))
        if not m:
            continue
        ow, oh, hsh, ofmt = int(m.group(1)), int(m.group(2)), int(m.group(3), 16), int(m.group(4))
        raw = open(path, 'rb').read()
        key = hashlib.sha1(raw).digest()
        if key not in done:
            im = Image.open(path).convert('RGBA').transpose(Image.FLIP_TOP_BOTTOM)
            w, h = im.size
            while max(w, h) > cap:
                w, h = max(4, w // 2), max(4, h // 2)
            w, h = max(4, w - w % 4), max(4, h - h % 4)
            im = im.resize((w, h), Image.LANCZOS) if (w, h) != im.size else im
            arr = np.asarray(im)
            bc = 1 if arr[:, :, 3].min() == 255 else 3
            off = len(data); levels = 0
            lw, lh, lim = w, h, im
            while True:
                a = np.asarray(lim)
                pw, ph = (lw + 3) // 4 * 4, (lh + 3) // 4 * 4
                if (pw, ph) != (lw, lh):   # small levels: padded to whole blocks
                    pad = np.zeros((ph, pw, 4), np.uint8); pad[:lh, :lw] = a
                    pad[lh:, :lw] = a[-1:]; pad[:, lw:] = pad[:, lw - 1:lw]; a = pad
                data += encode(a, bc); levels += 1
                if lw == 1 and lh == 1:
                    break
                lw, lh = max(1, lw // 2), max(1, lh // 2)
                lim = lim.resize((lw, lh), Image.BOX)
            done[key] = (w, h, bc, levels, off, len(data) - off)
            print('%3d/%d %s %dx%d -> %dx%d BC%d' % (n + 1, len(files), os.path.basename(path), *Image.open(path).size, w, h, bc), flush=True)
        w, h, bc, levels, off, size = done[key]
        entries.append((hsh, w, h, ow, oh, ofmt, bc, levels, off, size))
    entries.sort()
    head = struct.pack('<8sII', b'SM3DTEX1', len(entries), 0)
    table = b''.join(struct.pack('<QHHHHBBBBIII', e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7], 0, e[8], e[9], 0) for e in entries)
    base = len(head) + len(table)
    table = b''.join(struct.pack('<QHHHHBBBBIII', e[0], e[1], e[2], e[3], e[4], e[5], e[6], e[7], 0, base + e[8], e[9], 0) for e in entries)
    with open(out, 'wb') as f:
        f.write(head); f.write(table); f.write(data)
    print('%d names, %d images, %.1f MB -> %s' % (len(entries), len(done), (len(head) + len(table) + len(data)) / 2**20, out))


if __name__ == '__main__':
    main()
