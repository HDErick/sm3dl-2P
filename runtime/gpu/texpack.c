// SM3DL-nx: HD texture packs (tools/texpack.py makes the .pak from a Citra/Azahar custom texture
// pack). A game texture is replaced when CityHash64 of its bytes as they are in memory (Citra's
// original custom texture hash) is in the pack's index and the size and format agree.
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "texpack.h"
#include "msr_log.h"

// ---- CityHash64 (v1.1, by Geoff Pike and Jyrki Alakuijala, MIT); written out again here ----
static const u64 k0 = 0xc3a5c85c97cb3127ull, k1 = 0xb492b66fbe98f273ull, k2 = 0x9ae16a3b2f90404full;
static u64 f64(const u8* p) { u64 v; memcpy(&v, p, 8); return v; }
static u32 f32(const u8* p) { u32 v; memcpy(&v, p, 4); return v; }
static u64 rot(u64 v, int s) { return s == 0 ? v : (v >> s) | (v << (64 - s)); }
static u64 smix(u64 v) { return v ^ (v >> 47); }
static u64 bswap(u64 v) { return __builtin_bswap64(v); }
static u64 hl16m(u64 u, u64 v, u64 mul) {
    u64 a = (u ^ v) * mul; a ^= a >> 47;
    u64 b = (v ^ a) * mul; b ^= b >> 47;
    return b * mul;
}
static u64 hl16(u64 u, u64 v) { return hl16m(u, v, 0x9ddfea08eb382d69ull); }
static u64 h0to16(const u8* s, size_t n) {
    if (n >= 8) {
        u64 mul = k2 + n * 2, a = f64(s) + k2, b = f64(s + n - 8);
        u64 c = rot(b, 37) * mul + a, d = (rot(a, 25) + b) * mul;
        return hl16m(c, d, mul);
    }
    if (n >= 4) {
        u64 mul = k2 + n * 2, a = f32(s);
        return hl16m(n + (a << 3), f32(s + n - 4), mul);
    }
    if (n > 0) {
        u8 a = s[0], b = s[n >> 1], c = s[n - 1];
        u32 y = (u32)a + ((u32)b << 8), z = (u32)n + ((u32)c << 2);
        return smix(y * k2 ^ z * k0) * k2;
    }
    return k2;
}
static u64 h17to32(const u8* s, size_t n) {
    u64 mul = k2 + n * 2, a = f64(s) * k1, b = f64(s + 8), c = f64(s + n - 8) * mul, d = f64(s + n - 16) * k2;
    return hl16m(rot(a + b, 43) + rot(c, 30) + d, a + rot(b + k2, 18) + c, mul);
}
static u64 h33to64(const u8* s, size_t n) {
    u64 mul = k2 + n * 2, a = f64(s) * k2, b = f64(s + 8), c = f64(s + n - 24), d = f64(s + n - 32);
    u64 e = f64(s + 16) * k2, f = f64(s + 24) * 9, g = f64(s + n - 8), h = f64(s + n - 16) * mul;
    u64 u = rot(a + g, 43) + (rot(b, 30) + c) * 9, v = ((a + g) ^ d) + f + 1;
    u64 w = bswap((u + v) * mul) + h, x = rot(e + f, 42) + c;
    u64 y = (bswap((v + w) * mul) + g) * mul, z = e + f + c;
    a = bswap((x + z) * mul + y) + b;
    b = smix((z + a) * mul + d + h) * mul;
    return b + x;
}
typedef struct { u64 a, b; } P2;
static P2 wh32(u64 w, u64 x, u64 y, u64 z, u64 a, u64 b) {
    a += w; b = rot(b + a + z, 21);
    u64 c = a; a += x; a += y; b += rot(a, 44);
    P2 r = {a + z, b + c};
    return r;
}
static P2 wh(const u8* s, u64 a, u64 b) { return wh32(f64(s), f64(s + 8), f64(s + 16), f64(s + 24), a, b); }
u64 msr_city64(const u8* s, size_t n) {
    if (n <= 32) return n <= 16 ? h0to16(s, n) : h17to32(s, n);
    if (n <= 64) return h33to64(s, n);
    u64 x = f64(s + n - 40), y = f64(s + n - 16) + f64(s + n - 56), z = hl16(f64(s + n - 48) + n, f64(s + n - 24));
    P2 v = wh(s + n - 64, n, z), w = wh(s + n - 32, y + k1, x);
    x = x * k1 + f64(s);
    size_t left = (n - 1) & ~(size_t)63;
    do {
        x = rot(x + y + v.a + f64(s + 8), 37) * k1;
        y = rot(y + v.b + f64(s + 48), 42) * k1;
        x ^= w.b;
        y += v.a + f64(s + 40);
        z = rot(z + w.a, 33) * k1;
        v = wh(s, v.b * k1, x + w.a);
        w = wh(s + 32, z + w.b, y + f64(s + 16));
        u64 t = z; z = x; x = t;
        s += 64; left -= 64;
    } while (left != 0);
    return hl16(hl16(v.a, w.a) + smix(y) * k1 + z, hl16(v.b, w.b) + x);
}

// ---- the pack file -----------------------------------------------------------------------------
static FILE* g_f;
char texpack_path[512];
static TexPackEntry* g_e;
static u32 g_n;
unsigned texpack_hits, texpack_misses;

int texpack_open(const char* path) {
    FILE* f = fopen(path, "rb");
    if (!f) return 0;
    char magic[8]; u32 hd[2];
    if (fread(magic, 1, 8, f) != 8 || memcmp(magic, "SM3DTEX1", 8) || fread(hd, 4, 2, f) != 2 || !hd[0] || hd[0] > 100000) {
        fclose(f);
        msr_receipt("texture pack: %s is not an SM3DL-nx pack (tools/texpack.py)", path);
        return 0;
    }
    TexPackEntry* e = malloc(sizeof(TexPackEntry) * hd[0]);
    if (!e || fread(e, sizeof(TexPackEntry), hd[0], f) != hd[0]) { free(e); fclose(f); return 0; }
    g_f = f; g_e = e; g_n = hd[0];
    snprintf(texpack_path, sizeof texpack_path, "%s", path);
    msr_receipt("texture pack: %s, %u names", path, g_n);
    return 1;
}
int texpack_loaded(void) { return g_n != 0; }

// Bits per texel of the PICA texture formats, for the hashed size.
static const u8 k_bits[14] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};

const TexPackEntry* texpack_find(const u8* data, u32 w, u32 h, u32 fmt) {
    if (!g_n || fmt > 13) return 0;
    u64 hs = msr_city64(data, (size_t)w * h * k_bits[fmt] / 8);
    u32 lo = 0, hi = g_n;
    while (lo < hi) {
        u32 mid = (lo + hi) / 2;
        if (g_e[mid].hash < hs) lo = mid + 1; else hi = mid;
    }
    if (lo < g_n && g_e[lo].hash == hs && g_e[lo].orig_w == w && g_e[lo].orig_h == h) { texpack_hits++; return &g_e[lo]; }
    texpack_misses++;
    return 0;
}

static u32 g_file_size;
u32 texpack_file_size(void) {
    if (!g_f) return 0;
    if (!g_file_size) { long here = ftell(g_f); fseek(g_f, 0, SEEK_END); g_file_size = (u32)ftell(g_f); fseek(g_f, here, SEEK_SET); }
    return g_file_size;
}
int texpack_read_all(void* dst, u32 size) {
    // its own handle: the game thread may still read single entries meanwhile
    FILE* f = fopen(texpack_path, "rb");
    if (!f) return 0;
    u32 got = 0;
    while (got < size) {
        size_t n = fread((u8*)dst + got, 1, size - got < (4u << 20) ? size - got : (4u << 20), f);
        if (!n) break;
        got += (u32)n;
    }
    fclose(f);
    return got == size;
}
int texpack_read(const TexPackEntry* e, void* dst) {
    if (!g_f || fseek(g_f, e->offset, SEEK_SET) || fread(dst, 1, e->size, g_f) != e->size) return 0;
    return 1;
}
