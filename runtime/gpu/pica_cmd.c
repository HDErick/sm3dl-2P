// MSR-nx: PICA200 command processor. Reads a command list into the register file, feeds the shader
// units' upload ports, and on a draw fetches vertices, runs the vertex shader and hands triangles
// to the renderer.
//
// Command format (3dbrew "GPU/Commands"): a parameter word, then a header word: register id in
// bits 0-15, byte mask in 16-19, extra parameter count in 20-27, bit 31 "consecutive" (the extra
// words go to the following registers instead of the same one). Commands are padded to 8 bytes.
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include "msr_log.h"
#include "pica.h"
#include "texpack.h"
#include "frame_plan.h"
#include "eye_reuse.h"
#include <stdio.h>
#include <time.h>
#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

Pica g_pica;

float pica_f24(u32 v) {
    v &= 0xFFFFFF;
    u32 sign = v >> 23, exp = (v >> 16) & 0x7F, man = v & 0xFFFF;
    u32 bits;
    if (exp == 0 && man == 0) bits = sign << 31;
    else if (exp == 0x7F) bits = (sign << 31) | 0x7F800000u | (man << 7);
    else bits = (sign << 31) | ((exp + 64) << 23) | (man << 7);   // bias 63 -> 127
    float f;
    memcpy(&f, &bits, 4);
    return f;
}

static float f32_of(u32 v) { float f; memcpy(&f, &v, 4); return f; }

// Four float24 values packed into three words, most significant (w) first.
static Vec4 unpack_f24x4(const u32* w) {
    Vec4 r;
    r.x = pica_f24(w[2] & 0xFFFFFF);
    r.y = pica_f24(((w[1] & 0xFFFF) << 8) | (w[2] >> 24));
    r.z = pica_f24(((w[0] & 0xFF) << 16) | (w[1] >> 16));
    r.w = pica_f24(w[0] >> 8);
    return r;
}

u32 pica_vs_written[3];   // vertex float uniforms written since interp.c last cleared it (its window start)
static void uniform_word(ShaderUnit* u, u32 word) {
    u->f_stage[u->f_pos++] = word;
    if (u->f_pos < (u->f_wide ? 4u : 3u)) return;
    u->f_pos = 0;
    Vec4 v;
    if (u->f_wide) { v.x = f32_of(u->f_stage[3]); v.y = f32_of(u->f_stage[2]); v.z = f32_of(u->f_stage[1]); v.w = f32_of(u->f_stage[0]); }
    else v = unpack_f24x4(u->f_stage);
    if ((v.x != v.x || v.y != v.y || v.z != v.z || v.w != v.w)) {
        static int n;
        if (n++ < 20) msr_log("pica: uniform c%u is NaN from %s words %08X %08X %08X %08X", u->f_index,
                              u->f_wide ? "f32" : "f24", u->f_stage[0], u->f_stage[1], u->f_stage[2], u->f_stage[3]);
    }
    if (u->f_index < 96) {
        u->f[u->f_index] = v;
        if (u == &g_pica.vs) pica_vs_written[u->f_index >> 5] |= 1u << (u->f_index & 31);
    }
    u->f_index++;
}

// ---- vertex fetch and draws ---------------------------------------------------------------------

static const u32 k_attr_size[4] = {1, 1, 2, 4};

int (*pica_draw_hook)(int indexed);
void (*pica_sync_hook)(u32 vaddr, u32 size);
void (*pica_invalidate_hook)(u32 vaddr, u32 size);
void (*pica_fill_hook)(u32 start, u32 end, u32 value, u32 width);
int (*pica_gx_hook)(int op, const u32* d);
void (*pica_latch_hook)(int screen);
unsigned pica_program_version;

void pica_load_attributes(u32 index, Vec4* in) {
    const u32* r = g_pica.reg;
    u32 base = r[0x200] << 3;
    u64 fmt = (u64)r[0x201] | ((u64)(r[0x202] & 0xFFFF) << 32);
    u32 fixed_mask = (r[0x202] >> 16) & 0xFFF;
    u32 count = (r[0x202] >> 28) + 1;
    Vec4 attr[12];
    for (u32 a = 0; a < 12; a++) attr[a] = (Vec4){0, 0, 0, 1};
    for (u32 a = 0; a < count && a < 12; a++)
        if (fixed_mask & (1u << a)) attr[a] = g_pica.fixed_attr[a];
    for (int l = 0; l < 12; l++) {
        u32 off = r[0x203 + 3 * l], c1 = r[0x204 + 3 * l], c2 = r[0x205 + 3 * l];
        u32 n = c2 >> 28, stride = (c2 >> 16) & 0xFF;
        if (!n) continue;
        u8* p = pica_ptr(base + off + index * stride);
        if (!p) continue;
        u32 pos = 0;
        for (u32 k = 0; k < n; k++) {
            u32 id = k < 8 ? (c1 >> (4 * k)) & 0xF : (c2 >> (4 * (k - 8))) & 0xF;
            if (id >= 12) { pos += 4 * (id - 11); continue; }   // padding of 4, 8, 12 or 16 bytes
            u32 f = (u32)(fmt >> (4 * id)) & 0xF, type = f & 3, comps = (f >> 2) + 1;
            u32 sz = k_attr_size[type];
            pos = (pos + sz - 1) & ~(sz - 1);   // components align to their size
            float v[4] = {0, 0, 0, 1};
            for (u32 c = 0; c < comps; c++) {
                u8* q = p + pos + c * sz;
                switch (type) {
                case 0: v[c] = (float)(s8)q[0]; break;
                case 1: v[c] = (float)q[0]; break;
                case 2: { s16 s; memcpy(&s, q, 2); v[c] = (float)s; break; }
                case 3: { float fl; memcpy(&fl, q, 4); v[c] = fl; break; }
                }
            }
            pos += comps * sz;
            if (!(fixed_mask & (1u << id))) attr[id] = (Vec4){v[0], v[1], v[2], v[3]};
        }
    }
    // attribute i goes to the shader input register the permutation names
    u64 perm = (u64)r[0x2BB] | ((u64)r[0x2BC] << 32);
    for (u32 a = 0; a < count && a < 12; a++) in[(perm >> (4 * a)) & 0xF] = attr[a];
}

// Where each shader input comes from, for a renderer that fetches vertices itself (the Switch GPU
// reads the game's vertex bytes and decodes them in the vertex shader). Vertex lo of the draw is
// vertex 0 of the copied data; every loader's bytes for vertices lo .. lo + count - 1 are copied to
// one buffer, loader by loader, each starting on a 4-byte boundary. Same rules as
// pica_load_attributes above (the probe checks the two agree: MSR_VFETCH_CHECK).
int pica_vertex_layout(u32 lo, u32 count, PicaAttrSrc* in, PicaLoaderCopy* copies, u32* ncopies, u32* total) {
    const u32* r = g_pica.reg;
    u32 base = r[0x200] << 3;
    u64 fmt = (u64)r[0x201] | ((u64)(r[0x202] & 0xFFFF) << 32);
    u32 fixed_mask = (r[0x202] >> 16) & 0xFFF;
    u32 nattr = (r[0x202] >> 28) + 1;
    PicaAttrSrc attr[12];
    memset(attr, 0, sizeof attr);
    for (u32 a = 0; a < nattr && a < 12; a++)
        if (fixed_mask & (1u << a)) { attr[a].mode = 1; attr[a].fixed = g_pica.fixed_attr[a]; }
    u32 pos_out = 0;
    *ncopies = 0;
    for (int l = 0; l < 12; l++) {
        u32 off = r[0x203 + 3 * l], c1 = r[0x204 + 3 * l], c2 = r[0x205 + 3 * l];
        u32 n = c2 >> 28, stride = (c2 >> 16) & 0xFF;
        if (!n) continue;
        u32 src = pica_vaddr(base + off + lo * stride);
        if (!src) continue;
        PicaLoaderCopy* cp = &copies[(*ncopies)++];
        cp->src = src;
        cp->dst = pos_out;
        u32 pos = 0;
        for (u32 k = 0; k < n; k++) {
            u32 id = k < 8 ? (c1 >> (4 * k)) & 0xF : (c2 >> (4 * (k - 8))) & 0xF;
            if (id >= 12) { pos += 4 * (id - 11); continue; }
            u32 f = (u32)(fmt >> (4 * id)) & 0xF, type = f & 3, comps = (f >> 2) + 1;
            u32 sz = k_attr_size[type];
            pos = (pos + sz - 1) & ~(sz - 1);
            if (!(fixed_mask & (1u << id))) {
                attr[id].mode = 2;
                attr[id].offset = pos_out + pos;
                attr[id].stride = stride;
                attr[id].type = type;
                attr[id].comps = comps;
            }
            pos += comps * sz;
        }
        // exactly the bytes the vertices use: never past the end of the game's buffer
        u32 bytes = (count - 1) * stride + pos;
        cp->bytes = bytes;
        pos_out = (pos_out + bytes + 3) & ~3u;
    }
    for (u32 k = 0; k < 16; k++) { memset(&in[k], 0, sizeof in[k]); in[k].fixed = (Vec4){0, 0, 0, 1}; }
    u64 perm = (u64)r[0x2BB] | ((u64)r[0x2BC] << 32);
    for (u32 a = 0; a < nattr && a < 12; a++) in[(perm >> (4 * a)) & 0xF] = attr[a];
    *total = pos_out;
    return 1;
}

// What the vertex shader does with that layout (pica_vsh.glsl and the translated shaders,
// fetch_attr), for the probe's check.
Vec4 pica_fetch_attr(const PicaAttrSrc* s, const u8* data, u32 vid) {
    Vec4 v = {0, 0, 0, 1};
    if (s->mode == 1) return s->fixed;
    if (s->mode != 2) return v;
    float* c = &v.x;
    u32 a = s->offset + vid * s->stride, sz = k_attr_size[s->type];
    for (u32 k = 0; k < s->comps; k++) {
        const u8* q = data + a + k * sz;
        switch (s->type) {
        case 0: c[k] = (float)(s8)q[0]; break;
        case 1: c[k] = (float)q[0]; break;
        case 2: { s16 t; memcpy(&t, q, 2); c[k] = (float)t; break; }
        case 3: { float t; memcpy(&t, q, 4); c[k] = t; break; }
        }
    }
    return v;
}

#define MAX_DRAW 65536
static PicaVertex g_verts[MAX_DRAW];
static PicaVertex g_tris[MAX_DRAW * 3];

// Indexed draws reuse shaded vertices. The Windows software renderer can keep every u16 index
// for this draw without collisions, even when a triangle list revisits widely separated vertices.
#ifdef MSR_WINDOWS_FRONTEND
#define CACHE (1u << 16)
static u32 g_cache_generation;
#else
#define CACHE 256
#endif
static u32 g_cache_tag[CACHE];
static PicaVertex g_cache_v[CACHE];

static void shade(u32 index, PicaVertex* out) {
    Vec4 in[16], o[16];
    memset(in, 0, sizeof in);
    memset(o, 0, sizeof o);
    pica_load_attributes(index, in);
    pica_shader_run(&g_pica.vs, g_pica.reg + 0x2B0, in, o);
    pica_map_outputs(o, out);
}

#if defined(_WIN32) || defined(__SWITCH__)
static int spotlight_draw(const u32* r, unsigned n, float offset[2]) {
    if (n < 4 || n > 6 || (r[0x80] & 7) != 1 || (r[0x82] & 0x07FF07FFu) != ((128u << 16) | 128u) ||
        (r[0x8E] & 15) != 11)
        return 0;
    int msr_coop_spotlight_offset(float*, float*);
    if (!msr_coop_spotlight_offset(offset, offset + 1)) return 0;
    const u8* mask = pica_ptr(r[0x85] << 3);
    if (!mask) return 0;
    // The USA Rev 1 GameSpotlight layout uses one tiled 128x128 A4 mask.
    u64 hash = 1469598103934665603ull ^ ((128ull << 40) | (128ull << 20) | 11ull);
    for (unsigned k = 0; k < 8192; k++) hash = (hash ^ mask[k]) * 1099511628211ull;
    return hash == 0x5882F3258D1E886Bull;
}

static float spotlight_span(const PicaVertex* v, unsigned n, int axis) {
    for (unsigned i = 1; i < n; i++) {
        float uv = v[i].uv0[axis] - v[0].uv0[axis];
        if (fabsf(uv) < 0.5f || fabsf(v[i].uv0[!axis] - v[0].uv0[!axis]) > 0.001f) continue;
        float x = (v[i].pos.x / v[i].pos.w - v[0].pos.x / v[0].pos.w) * pica_f24(g_pica.reg[0x41]);
        float y = (v[i].pos.y / v[i].pos.w - v[0].pos.y / v[0].pos.w) * pica_f24(g_pica.reg[0x43]);
        return sqrtf(x * x + y * y) / fabsf(uv);
    }
    return 0.0f;
}

#ifdef __SWITCH__
int pica_spotlight_uv_offset(int indexed, float uv[2]) {
    const u32* r = g_pica.reg;
    unsigned n = r[0x228];
    float offset[2];
    if (!spotlight_draw(r, n, offset)) return 0;
    u32 ib = r[0x227];
    const u8* indices = indexed ? pica_ptr((r[0x200] << 3) + (ib & 0x0FFFFFFF)) : NULL;
    if (indexed && !indices) return 0;
    PicaVertex vertices[6];
    for (unsigned i = 0; i < n; i++) {
        u32 index = r[0x22A] + i;
        if (indices) {
            if (ib >> 31) { u16 value; memcpy(&value, indices + 2 * i, 2); index = value; }
            else index = indices[i];
        }
        shade(index, &vertices[i]);
    }
    float width = spotlight_span(vertices, n, 0), height = spotlight_span(vertices, n, 1);
    if (!(width > 0.0f && height > 0.0f)) return 0;
    uv[0] = offset[0] / width;
    uv[1] = offset[1] / height;
    return 1;
}
#endif

// Split the quad at the line equidistant from both players. Each side samples the original mask
// centered on its nearer player. This keeps the game's edge and fade without blending darkness twice.
static void draw_spotlight(const PicaVertex* v, unsigned n, const float offset[2]) {
    float width = spotlight_span(v, n, 0), height = spotlight_span(v, n, 1);
    if (!(width > 0.0f && height > 0.0f) || n > 6) {
        pica_draw_triangles(v, n);
        return;
    }
    float u = offset[0] / width, t = offset[1] / height;
    PicaVertex triangles[24];
    unsigned count = 0;
    for (unsigned i = 0; i < n; i += 3) {
        float d[3];
        for (int j = 0; j < 3; j++)
            d[j] = (v[i + j].uv0[0] - 0.5f - 0.5f * u) * width * offset[0] +
                   (v[i + j].uv0[1] - 0.5f - 0.5f * t) * height * offset[1];
        for (int side = 0; side < 2; side++) {
            PicaVertex poly[4];
            unsigned corners = 0;
            for (int j = 0, prev = 2; j < 3; prev = j++) {
                const PicaVertex* a = &v[i + prev], *b = &v[i + j];
                int inside = side ? d[j] >= 0.0f : d[j] <= 0.0f;
                int inside_prev = side ? d[prev] >= 0.0f : d[prev] <= 0.0f;
                if (inside != inside_prev) {
                    float f = d[prev] / (d[prev] - d[j]);
                    PicaVertex cut = *a;
                    cut.pos.x += (b->pos.x - a->pos.x) * f;
                    cut.pos.y += (b->pos.y - a->pos.y) * f;
                    cut.uv0[0] += (b->uv0[0] - a->uv0[0]) * f;
                    cut.uv0[1] += (b->uv0[1] - a->uv0[1]) * f;
                    poly[corners++] = cut;
                }
                if (inside) poly[corners++] = *b;
            }
            if (side) for (unsigned j = 0; j < corners; j++) {
                poly[j].uv0[0] -= u;
                poly[j].uv0[1] -= t;
            }
            for (unsigned j = 1; j + 1 < corners; j++) {
                triangles[count++] = poly[0];
                triangles[count++] = poly[j];
                triangles[count++] = poly[j + 1];
            }
        }
    }
    pica_draw_triangles(triangles, count);
}
#endif

static void assemble_and_draw(const PicaVertex* v, unsigned n, const float* spotlight) {
    u32 mode = (g_pica.reg[0x25E] >> 8) & 3;
    unsigned t = 0;
    if (mode == 0 || mode == 3) {          // triangle list (3: geometry shader primitives)
        for (unsigned i = 0; i + 2 < n && t + 3 <= MAX_DRAW * 3; i += 3) {
            g_tris[t++] = v[i]; g_tris[t++] = v[i + 1]; g_tris[t++] = v[i + 2];
        }
    } else if (mode == 1) {                // strip
        for (unsigned i = 0; i + 2 < n && t + 3 <= MAX_DRAW * 3; i++) {
            if (i & 1) { g_tris[t++] = v[i + 1]; g_tris[t++] = v[i]; g_tris[t++] = v[i + 2]; }
            else { g_tris[t++] = v[i]; g_tris[t++] = v[i + 1]; g_tris[t++] = v[i + 2]; }
        }
    } else {                               // fan
        for (unsigned i = 1; i + 1 < n && t + 3 <= MAX_DRAW * 3; i++) {
            g_tris[t++] = v[0]; g_tris[t++] = v[i]; g_tris[t++] = v[i + 1];
        }
    }
    if (!t) return;
#if defined(_WIN32) || defined(__SWITCH__)
    if (spotlight) {
        draw_spotlight(g_tris, t, spotlight);
        return;
    }
#else
    (void)spotlight;
#endif
    pica_draw_triangles(g_tris, t);
}

// MSR_VFETCH_CHECK: compares the renderer-side vertex fetch (pica_vertex_layout + pica_fetch_attr)
// with pica_load_attributes on every draw.
static int g_vfc = -1;
static unsigned long long g_vfc_checked, g_vfc_bad, g_vfc_draws;
static void vfetch_check(int indexed) {
    const u32* r = g_pica.reg;
    u32 n = r[0x228], first = r[0x22A], lo = first, hi = first + n - 1;
    if (!n) return;
    if (indexed) {
        u32 ib = r[0x227];
        const u8* idx = pica_ptr((r[0x200] << 3) + (ib & 0x0FFFFFFF));
        if (!idx) return;
        int wide = (ib >> 31) & 1;
        lo = ~0u; hi = 0;
        for (u32 i = 0; i < n; i++) {
            u32 v; if (wide) { u16 t; memcpy(&t, idx + 2 * i, 2); v = t; } else v = idx[i];
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
    }
    u32 count = hi - lo + 1;
    if (count > 65536) return;
    static PicaAttrSrc src[16];
    static PicaLoaderCopy cp[12];
    static u8 data[65536 * 64 + 4096];
    u32 nc, total;
    pica_vertex_layout(lo, count, src, cp, &nc, &total);
    if (total > sizeof data) return;
    for (u32 k = 0; k < nc; k++) memcpy(data + cp[k].dst, g_mem + cp[k].src, cp[k].bytes);
    g_vfc_draws++;
    for (u32 i = 0; i < count; i += (count > 64 ? count / 64 : 1)) {
        Vec4 ref[16];
        for (int k = 0; k < 16; k++) ref[k] = (Vec4){0, 0, 0, 1};
        pica_load_attributes(lo + i, ref);
        for (int k = 0; k < 16; k++) {
            Vec4 g = pica_fetch_attr(&src[k], data, i);
            g_vfc_checked++;
            if (memcmp(&g, &ref[k], sizeof g)) {
                if (g_vfc_bad++ < 10)
                    msr_receipt("vfetch check: input %d vertex %u: %g %g %g %g vs %g %g %g %g (mode %u)", k, lo + i, g.x, g.y, g.z, g.w,
                                ref[k].x, ref[k].y, ref[k].z, ref[k].w, src[k].mode);
            }
        }
    }
}

// MSR_VTIME: measures the CPU cost of the GPU renderer's vertex fetch (every vertex a draw uses,
// decoded once), so speed work can be planned from numbers.
static int pica_vtime = -1;
static double g_vtime_ns;
static unsigned long long g_vtime_verts;
static void vtime_draw(int indexed) {
    const u32* r = g_pica.reg;
    u32 n = r[0x228], first = r[0x22A], lo = first, hi = first + n - 1;
    if (!n) return;
    if (indexed) {
        u32 ib = r[0x227];
        const u8* idx = pica_ptr((r[0x200] << 3) + (ib & 0x0FFFFFFF));
        if (!idx) return;
        int wide = (ib >> 31) & 1;
        lo = ~0u; hi = 0;
        for (u32 i = 0; i < n; i++) {
            u32 v; if (wide) { u16 t; memcpy(&t, idx + 2 * i, 2); v = t; } else v = idx[i];
            if (v < lo) lo = v;
            if (v > hi) hi = v;
        }
    }
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    static volatile float sink;
    for (u32 i = lo; i <= hi; i++) { Vec4 in[16]; pica_load_attributes(i, in); sink += in[0].x; }
    clock_gettime(CLOCK_MONOTONIC, &b);
    g_vtime_ns += (b.tv_sec - a.tv_sec) * 1e9 + (b.tv_nsec - a.tv_nsec);
    g_vtime_verts += hi - lo + 1;
}

// ---- vertex shader keys --------------------------------------------------------------------------
// A vertex shader configuration is the game's PICA program (only the instructions reachable from the
// entry point, with the swizzle patterns they use) plus the output setup. Its 64-bit key names the
// translated Switch shader in the shader pack. New configurations can be written to a file
// (pica_vs_dump_path) for the translator, tools/shaders/pica2glsl.py.
static u64 fnv(u64 h, u32 v) { for (int i = 0; i < 4; i++) { h ^= (v >> (8 * i)) & 0xFF; h *= 0x100000001B3ull; } return h; }

static u64 program_hash(const ShaderUnit* u, u32 entry) {
    static u8 seen[4096];
    static u16 work[4096];
    memset(seen, 0, sizeof seen);
    int n = 0;
    work[n++] = (u16)entry;
    u64 h = 0xCBF29CE484222325ull;
    while (n) {
        u32 pc = work[--n];
        while (pc < 4096 && !seen[pc]) {
            seen[pc] = 1;
            u32 w = u->program[pc], op = w >> 26;
            u32 D = (w >> 10) & 0xFFF, N = w & 0xFF;
            if (op == 0x22) break;   // END
            if ((op >= 0x24 && op <= 0x29) || op == 0x2C || op == 0x2D) {
                if (n < 4090) work[n++] = (u16)D;
                if ((op >= 0x24 && op <= 0x28) && n < 4090 && D + N < 4096) work[n++] = (u16)(D + N);
                if (op == 0x29 && n < 4090 && D + 1 < 4096) work[n++] = (u16)(D + 1);
            }
            pc++;
        }
    }
    for (u32 pc = 0; pc < 4096; pc++) {
        if (!seen[pc]) continue;
        u32 w = u->program[pc], op = w >> 26;
        h = fnv(h, pc);
        h = fnv(h, w);
        if (op >= 0x30) h = fnv(h, u->swizzle[w & 0x1F]);
        else if (op < 0x20 || op == 0x2E || op == 0x2F) h = fnv(h, u->swizzle[w & 0x7F]);
    }
    return h;
}

const char* pica_vs_dump_path;
void (*pica_vs_check_hook)(void);   // the probe's translation check
static unsigned g_key_version = ~0u;
static u32 g_key_entry;
static u64 g_key_prog;

void pica_vs_dump(u64 h, const char* path) {
    const u32* r = g_pica.reg;
    FILE* f = fopen(path, "ab");
    if (!f) return;
    u32 hdr[13] = {0x31535650u /* "PVS1" */, (u32)h, (u32)(h >> 32), r[0x2BA] & 0xFFFF, r[0x2BD], r[0x4F] & 7};
    for (int k = 0; k < 7; k++) hdr[6 + k] = r[0x50 + k];
    fwrite(hdr, 4, 13, f);
    fwrite(g_pica.vs.program, 4, 4096, f);
    fwrite(g_pica.vs.swizzle, 4, 128, f);
    fclose(f);
}

u64 pica_vs_key(void) {
    const u32* r = g_pica.reg;
    u32 entry = r[0x2BA] & 0xFFFF;
    if (g_key_version != pica_program_version || g_key_entry != entry) {
        g_key_prog = program_hash(&g_pica.vs, entry);
        g_key_version = pica_program_version;
        g_key_entry = entry;
    }
    u64 h = fnv(g_key_prog, entry);
    h = fnv(h, r[0x2BD]);
    h = fnv(h, r[0x4F] & 7);
    for (int k = 0; k < 7; k++) h = fnv(h, r[0x50 + k]);
    if (pica_vs_dump_path) {
        #define SEEN_MAX 4096
        static u64 seen_keys[SEEN_MAX];
        static unsigned nseen;
        for (unsigned k = 0; k < nseen; k++) if (seen_keys[k] == h) return h;
        if (nseen < SEEN_MAX) seen_keys[nseen++] = h;
        pica_vs_dump(h, pica_vs_dump_path);
    }
    return h;
}

// ---- fragment shader keys ------------------------------------------------------------------------
// The registers that decide what the fragment shader does (texture units on, combiner sources,
// operands and modes, lighting setup, alpha test function, w-buffer), with only the bits the shader
// reads. Colors, light values and lookup tables stay uniforms. Must match the reg() reads in
// runtime/gpu/dk/pica_fsh.glsl.
static const u32 k_fs_regs[][2] = {
    {0x80, 0x2007}, {0x83, 0x70000000}, {0x8F, 1}, {0xE0, 0xFF00}, {0x104, 0x71}, {0x1C6, 1},
    {0xC0, 0x0FFF0FFF}, {0xC1, 0x00FFFFFF}, {0xC2, 0x000F000F}, {0xC4, 0x00030003},
    {0xC8, 0x0FFF0FFF}, {0xC9, 0x00FFFFFF}, {0xCA, 0x000F000F}, {0xCC, 0x00030003},
    {0xD0, 0x0FFF0FFF}, {0xD1, 0x00FFFFFF}, {0xD2, 0x000F000F}, {0xD4, 0x00030003},
    {0xD8, 0x0FFF0FFF}, {0xD9, 0x00FFFFFF}, {0xDA, 0x000F000F}, {0xDC, 0x00030003},
    {0xF0, 0x0FFF0FFF}, {0xF1, 0x00FFFFFF}, {0xF2, 0x000F000F}, {0xF4, 0x00030003},
    {0xF8, 0x0FFF0FFF}, {0xF9, 0x00FFFFFF}, {0xFA, 0x000F000F}, {0xFC, 0x00030003},
    // lighting (zero when lighting is off)
    {0x1C2, 7}, {0x1C3, ~0u}, {0x1C4, ~0u}, {0x1D0, ~0u}, {0x1D1, ~0u}, {0x1D2, ~0u}, {0x1D9, ~0u},
    {0x149, 0xF}, {0x159, 0xF}, {0x169, 0xF}, {0x179, 0xF}, {0x189, 0xF}, {0x199, 0xF}, {0x1A9, 0xF}, {0x1B9, 0xF},
};
#define FS_NREGS (sizeof k_fs_regs / sizeof k_fs_regs[0])
#define FS_LIGHT_FIRST 30
const char* pica_fs_dump_path;

static void fs_values(u32* v) {
    const u32* r = g_pica.reg;
    int lit = (r[0x8F] & 1) && !(r[0x1C6] & 1);
    for (u32 k = 0; k < FS_NREGS; k++)
        v[k] = (k >= FS_LIGHT_FIRST && !lit) ? 0 : r[k_fs_regs[k][0]] & k_fs_regs[k][1];
    v[FS_NREGS] = (r[0x6D] & 1) ? 0 : 1;   // w-buffer
}

void pica_fs_dump(u64 h, const char* path) {
    u32 v[FS_NREGS + 1];
    fs_values(v);
    FILE* f = fopen(path, "ab");
    if (!f) return;
    u32 hdr[4] = {0x31534650u /* "PFS1" */, (u32)h, (u32)(h >> 32), (u32)FS_NREGS};
    fwrite(hdr, 4, 4, f);
    for (u32 k = 0; k < FS_NREGS; k++) { u32 pair[2] = {k_fs_regs[k][0], v[k]}; fwrite(pair, 4, 2, f); }
    fwrite(&v[FS_NREGS], 4, 1, f);
    fclose(f);
}

// The current configuration as register/value pairs (the same values the key is made from), for
// specializing the fragment shader on the Switch. Returns the pair count.
unsigned pica_fs_pairs(u32* regs, u32* vals, u32* wbuf) {
    u32 v[FS_NREGS + 1];
    fs_values(v);
    for (u32 k = 0; k < FS_NREGS; k++) { regs[k] = k_fs_regs[k][0]; vals[k] = v[k]; }
    *wbuf = v[FS_NREGS];
    return FS_NREGS;
}

u64 pica_fs_key(void) {
    u32 v[FS_NREGS + 1];
    fs_values(v);
    u64 h = 0x84222325CBF29CE4ull;   // a different start from the vertex keys
    for (u32 k = 0; k <= FS_NREGS; k++) h = fnv(h, v[k]);
    // Bit 63 is kept clear: the shader pack marks a configuration's early-depth variant by setting
    // it (tools/shaders/fsgen.py). A key with bit 63 set by the hash itself found the other
    // variant, or nothing, in test builds 7 and 8.
    h &= ~(1ull << 63);
    if (pica_fs_dump_path) {
        static u64 seen_keys[4096];
        static unsigned nseen;
        for (unsigned k = 0; k < nseen; k++) if (seen_keys[k] == h) return h;
        if (nseen < 4096) seen_keys[nseen++] = h;
        pica_fs_dump(h, pica_fs_dump_path);
    }
    return h;
}

// Render-target statistics for planning the GPU renderer's speed work: which surfaces are drawn to,
// and how often a draw samples a texture that an earlier draw rendered (render to texture).
#define RT_MAX 64
static u32 g_rt_addr[RT_MAX], g_rt_wh[RT_MAX], g_rt_draws[RT_MAX], g_rt_sampled[RT_MAX], g_rt_n;
unsigned pica_stat_rtt_draws, pica_stat_tex_binds, pica_stat_rt_switches;
static u32 g_last_rt;
static int rt_find(u32 a) { for (u32 k = 0; k < g_rt_n; k++) if (g_rt_addr[k] == a) return (int)k; return -1; }
static void rt_stats(void) {
    const u32* r = g_pica.reg;
    u32 a = r[0x11D] << 3;
    u32 wh = r[0x11E];
    int k = rt_find(a);
    if (k < 0 && g_rt_n < RT_MAX) { k = (int)g_rt_n++; g_rt_addr[k] = a; g_rt_wh[k] = wh; }
    if (k >= 0) g_rt_draws[k]++;
    if (a != g_last_rt) { pica_stat_rt_switches++; g_last_rt = a; }
    static const u32 addr_reg[3] = {0x85, 0x95, 0x9D};
    int any = 0;
    for (int u = 0; u < 3; u++) {
        if (!((r[0x80] >> u) & 1)) continue;
        pica_stat_tex_binds++;
        int t = rt_find(r[addr_reg[u]] << 3);
        if (t >= 0) { g_rt_sampled[t]++; any = 1; }
    }
    if (any) pica_stat_rtt_draws++;
}
void pica_rt_summary(void) {
    if (g_vfc > 0) msr_receipt("vfetch check: %llu draws, %llu inputs compared, %llu differ", g_vfc_draws, g_vfc_checked, g_vfc_bad);
    extern unsigned fp_realigned;
    msr_receipt("frame plan: %u of %u GPU operations skipped (they fed no shown screen), %u realigned", fp_skipped_ops, fp_total_ops, fp_realigned);
    msr_receipt("right eye reuse: %u draws skipped, %u drawn, %u times made real, %u failures", eye_skipped, eye_drawn_right,
                eye_materialized, eye_failures);
    if (pica_vtime > 0)
        msr_receipt("vertex fetch: %llu vertices decoded in %.1f ms of CPU time", g_vtime_verts, g_vtime_ns / 1e6);
    extern unsigned gx_stat[4];
    msr_receipt("gx stats: %u DMA, %u fills, %u display transfers, %u texture copies", gx_stat[0], gx_stat[1],
                gx_stat[2], gx_stat[3]);
    msr_receipt("gpu stats: %u texture binds, %u draws sample a render target, %u render target switches",
                pica_stat_tex_binds, pica_stat_rtt_draws, pica_stat_rt_switches);
    for (u32 k = 0; k < g_rt_n; k++)
        msr_receipt("  target %08X %ux%u: %u draws, sampled %u times", g_rt_addr[k], g_rt_wh[k] & 0x7FF,
                    ((g_rt_wh[k] >> 12) & 0x3FF) + 1, g_rt_draws[k], g_rt_sampled[k]);
}

// What a draw reads and writes, for frame_plan.c. Texture sizes from the PICA format's bits per texel.
static const u8 k_tex_bits[16] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8, 0, 0};
static u32 va_of(u32 paddr) { u32 v = pica_vaddr(paddr); return v ? v : paddr; }
int pica_plan_draw(u32 nverts) {
    const u32* r = g_pica.reg;
    u32 w = r[0x11E] & 0x7FF, h = ((r[0x11E] >> 12) & 0x3FF) + 1;
    u32 cfmt = (r[0x117] >> 16) & 7, cbpp = cfmt == 0 ? 4 : cfmt == 1 ? 3 : 2;
    u32 dfmt = r[0x116] & 3, dbpp = dfmt == 0 ? 2 : dfmt == 3 ? 4 : 3;
    u32 c = va_of(r[0x11D] << 3), d = va_of(r[0x11C] << 3);
    u32 rd[12], wr[4];
    unsigned nrd = 0, nwr = 0;
    int dest_read = (r[0x112] & 0xF) != 0 || nverts != 6;
    if (r[0x113] & 0xF) { wr[2 * nwr] = c; wr[2 * nwr + 1] = c + w * h * cbpp; nwr++; }
    if (r[0x115] & 3) { wr[2 * nwr] = d; wr[2 * nwr + 1] = d + w * h * dbpp; nwr++; }
    if (dest_read && (r[0x113] & 0xF)) { rd[2 * nrd] = c; rd[2 * nrd + 1] = c + w * h * cbpp; nrd++; }
    if ((r[0x114] & 3) || (dest_read && (r[0x115] & 3))) { rd[2 * nrd] = d; rd[2 * nrd + 1] = d + w * h * dbpp; nrd++; }
    static const u32 k_unit[3][3] = {{0x85, 0x82, 0x8E}, {0x95, 0x92, 0x96}, {0x9D, 0x9A, 0x9E}};
    u64 sig = 0xCBF29CE484222325ull;
    unsigned tex0 = nrd;
    for (int u = 0; u < 3; u++) {
        if (!((r[0x80] >> u) & 1)) continue;
        u32 a = va_of(r[k_unit[u][0]] << 3), tw = r[k_unit[u][1]] >> 16, th = r[k_unit[u][1]] & 0x7FF;
        u32 bytes = tw * th * k_tex_bits[r[k_unit[u][2]] & 15] / 8;
        rd[2 * nrd] = a; rd[2 * nrd + 1] = a + bytes; nrd++;
        sig = fnv(sig, a);
    }
    sig = fnv(sig, c);
    sig = fnv(sig, d);
    sig = fnv(sig, nverts);
    extern int msr_eye_skip;   // os/hle_hid_gsp.c: a right-eye draw nobody sees
    int run = !msr_eye_skip && fp_op(FP_DRAW, sig, rd, nrd, wr, nwr, !dest_read);
    // the right eye's draws that repeat the left eye's (gpu/eye_reuse.c)
    return eye_draw(run, c, d, w * h * cbpp, w * h * dbpp, (r[0x113] & 0xF) != 0, (r[0x115] & 3) != 0,
                    dest_read, rd + 2 * tex0, nrd - tex0);
}

// The float uniforms this draw's vertex shader reads, found by running it on up to eight of the
// draw's vertices (interp.c; kept per kind of draw there).
int interp_cur_indexed;
void pica_draw_reads(u32* m) {
    extern u32* pica_shader_reads;
    const u32* r = g_pica.reg;
    u32 n = r[0x228], first = r[0x22A], ib = r[0x227];
    int indexed = interp_cur_indexed;
    u8* idx = indexed ? pica_ptr((r[0x200] << 3) + (ib & 0x0FFFFFFF)) : 0;
    m[0] = m[1] = m[2] = 0;
    if (!n || (indexed && !idx)) return;
    pica_shader_reads = m;
    for (u32 j = 0; j < 8 && j < n; j++) {
        u32 at = n <= 8 ? j : (u32)((u64)j * (n - 1) / 7), index;
        if (!indexed) index = first + at;
        else if (ib >> 31) { u16 t; memcpy(&t, idx + 2 * at, 2); index = t; }
        else index = idx[at];
        PicaVertex v;
        shade(index, &v);
    }
    pica_shader_reads = 0;
}
static void draw_inner(int indexed);
void interp_draw_pre(void);
void interp_draw_post(void);
extern int interp_replaying;   // gpu/interp.c: an in-between frame is being drawn
static void draw(int indexed) {
#if defined(_WIN32) || defined(__SWITCH__)
    extern int msr_coop_cosmic_eye_buffers(u32, u32, u32*, u32*);
    u32* r = g_pica.reg;
    const u32 base = r[0x200], vertex = r[0x203], index = r[0x227];
    const u32 offset_mask = 0x0fffffffu;
    u32 eye_vertices, eye_indices;
    const int clone_eyes = indexed && !interp_replaying && base == (0x18000000u >> 3) &&
        msr_coop_cosmic_eye_buffers((base << 3) + (vertex & offset_mask),
                                   (base << 3) + (index & offset_mask), &eye_vertices, &eye_indices);
    if (clone_eyes) {
        r[0x200] = 0x20000000u >> 3;
        r[0x203] = (vertex & ~offset_mask) | (eye_vertices - 0x20000000u);
        r[0x227] = (index & ~offset_mask) | (eye_indices - 0x20000000u);
    }
#endif
    interp_cur_indexed = indexed;
    { MSR_PERF_BEGIN(PERF_SNAP); interp_draw_pre(); MSR_PERF_END(PERF_SNAP); }
    draw_inner(indexed);
    interp_draw_post();
    if (!interp_replaying) eye_draw_done();   // a right eye draw sent to the left eye's images: its targets back
#if defined(_WIN32) || defined(__SWITCH__)
    if (clone_eyes) {
        r[0x200] = base;
        r[0x203] = vertex;
        r[0x227] = index;
    }
#endif
}
// Probe: MSR_TEXDUMP=<file> appends every distinct texture the draws use (u32 w, h, format, size,
// then its bytes as in memory) for matching against a custom texture pack's hashes.
static void tex_dump(const u32* r) {
    static FILE* f;
    static int on = -1;
    static u64 seen[8192];
    static unsigned nseen;
    if (on < 0) {
        const char* e = getenv("MSR_TEXDUMP"); on = e != 0; if (e) f = fopen(e, "wb");
        const char* tp = getenv("MSR_TEXPACK");   // probe: count the textures an HD pack replaces
        if (tp && texpack_open(tp)) on = 1;
    }
    if (!on) return;
    static const u32 regs[3][3] = {{0x82, 0x85, 0x8E}, {0x92, 0x95, 0x96}, {0x9A, 0x9D, 0x9E}};
    static const u8 bits[14] = {32, 24, 16, 16, 16, 16, 16, 8, 8, 8, 4, 4, 4, 8};
    for (int u = 0; u < 3; u++) {
        if (!((r[0x80] >> u) & 1)) continue;
        u32 w = (r[regs[u][0]] >> 16) & 0x7FF, h = r[regs[u][0]] & 0x7FF, fmt = r[regs[u][2]] & 0xF;
        u32 v = pica_vaddr(r[regs[u][1]] << 3);
        if (!v || !w || !h || fmt > 13) continue;
        u32 size = w * h * bits[fmt] / 8;
        u64 hs = 1469598103934665603ull ^ ((u64)w << 40 | (u64)h << 20 | fmt);
        for (u32 k = 0; k < size; k++) { hs ^= g_mem[v + k]; hs *= 1099511628211ull; }
        int dup = 0;
        for (unsigned k = 0; k < nseen; k++) if (seen[k] == hs) { dup = 1; break; }
        if (dup || nseen >= 8192) continue;
        seen[nseen++] = hs;
        if (getenv("MSR_TEXLOG")) { extern u64 sched_now_ns(void); msr_log("texlog: t %.3f %08X %ux%u fmt %u hash %016llX n %u", sched_now_ns() / 1e9, v, w, h, fmt, (unsigned long long)hs, nseen - 1); }
        if (texpack_loaded()) {
            const TexPackEntry* te = texpack_find(g_mem + v, w, h, fmt);
            msr_log("texpack: %08X %ux%u fmt %u %s", v, w, h, fmt, te ? "replaced" : "kept");
        }
        if (!f) continue;
        u32 more = w * h * 4;   // the bytes after it too: Citra's pack hash reads w*h*(decoded bytes per pixel)
        u32 hd[4] = {w, h, fmt, more};
        fwrite(hd, 4, 4, f);
        fwrite(g_mem + v, 1, more, f);
        fflush(f);
    }
}
// Widescreen: a draw made with the world camera (its projection's x scale, os/hle_hid_gsp.c
// msr_wide_world, among the vertex shader's constants); its picture is already 16/15 wider.
int pica_world_draw(void) {
    int pica_vs_reads(unsigned reg), msr_world_xs_match(float);
    if (!msr_world_xs_match(g_pica.vs.f[87].x)) return 0;   // the game keeps the projection in c86-c89 (c87: clip y)
    return pica_vs_reads(87);
}
// Widescreen: where a 2D draw (no depth test, up to 64 vertices) outside the world camera sits
// along the screen's width (clip y). 1: it reaches both side edges with a few vertices (a fade, a
// wipe, a backdrop, a bar) and fills the wider picture. 2 / 3: all of it is in the outer half on the
// clip -y / +y side and near that edge (the timer, the coin counter): it keeps its place from that
// edge of the wider picture, as a widescreen game's corner HUD does (4: pieces of both sides in
// one draw; 5: part of the way, pica_wide_weight). 0: the rest, fitted in around
// the centre. (Both rules are TriAevum-Switch's ideas for its 16:9 menus and HUD.)
typedef struct { float y0, y1, x0, x1, w; } WBox;
static WBox g_wlast[96];        // the last frame's groups of touching HUD pieces, each with its place
static unsigned g_nwlast;
float pica_wide_weight;   // class 5: -1 (the clip -y edge) to 1 (the +y edge), 0 the middle
static u32 msr_tgt_pending_a, msr_tgt_pending_dim;
int pica_draw_wide_class(int indexed) {
    const u32* r = g_pica.reg;
    u32 n = r[0x228], first = r[0x22A], ib = r[0x227], mode = (r[0x25E] >> 8) & 3;
    if (n < 3 || (r[0x107] & 1)) return 0;
    u8* idx = indexed ? pica_ptr((r[0x200] << 3) + (ib & 0x0FFFFFFF)) : 0;
    if (indexed && !idx) return 0;
    static float ys[96], xs[96];
    int whole = n <= 96;                    // every vertex, in order: triangles can be told apart
    u32 m = whole ? n : 96, stepv = whole ? 1 : n / 96;
    for (u32 i = 0; i < m; i++) {
        u32 index, at = i * stepv;
        if (!indexed) index = first + at;
        else if (ib >> 31) { u16 t; memcpy(&t, idx + 2 * at, 2); index = t; }
        else index = idx[at];
        PicaVertex v;
        shade(index, &v);
        if (!(v.pos.w > 1e-6f)) return 0;
        ys[i] = v.pos.y / v.pos.w; xs[i] = v.pos.x / v.pos.w;
    }
    float y0 = 9, y1 = -9, x0 = 9, x1 = -9;
    int lo = 0, hi = 0, mid = 0, both = 0;
    WBox side[2] = {{9, -9, 9, -9, 0}, {9, -9, 9, -9, 0}};   // the pieces on the clip -y side, on the +y side
    if (whole) {   // triangle by triangle (text keeps its unused letters as empty triangles at the origin: left out)
        u32 step = mode == 0 ? 3 : 1;
        for (u32 i = 0; i + 2 < n; i += step) {
            u32 a = mode == 2 ? 0 : i, b = i + 1, c = i + 2;
            float area = (xs[b] - xs[a]) * (ys[c] - ys[a]) - (xs[c] - xs[a]) * (ys[b] - ys[a]);
            if (area < 1e-7f && area > -1e-7f) continue;
            float t0 = ys[a], t1 = ys[a], u0 = xs[a], u1 = xs[a];
            if (ys[b] < t0) t0 = ys[b]; if (ys[c] < t0) t0 = ys[c];
            if (ys[b] > t1) t1 = ys[b]; if (ys[c] > t1) t1 = ys[c];
            if (xs[b] < u0) u0 = xs[b]; if (xs[c] < u0) u0 = xs[c];
            if (xs[b] > u1) u1 = xs[b]; if (xs[c] > u1) u1 = xs[c];
            if (t0 < y0) y0 = t0;
            if (t1 > y1) y1 = t1;
            if (u0 < x0) x0 = u0;
            if (u1 > x1) x1 = u1;
            if (t0 >= 0.55f || t1 <= -0.55f) {
                WBox* sb = &side[t0 >= 0.55f];
                if (t0 < sb->y0) sb->y0 = t0; if (t1 > sb->y1) sb->y1 = t1; if (u0 < sb->x0) sb->x0 = u0; if (u1 > sb->x1) sb->x1 = u1;
            }
            if (t0 >= 0.55f) hi++; else if (t1 <= -0.55f) lo++; else mid++;
        }
        if (!lo && !hi && !mid) return 0;
        // (a draw across the whole width is not treated apart: a wipe is several draws that must stay joined;
        // squeezed like the rest, with its vertices on the screen's edge left there by the vertex shader)
        if (hi && lo && !mid) { if (mode != 0) return 0; both = 1; }   // pieces at both sides, none across the middle (4, below)
    } else {
        for (u32 i = 0; i < m; i++) { if (ys[i] < y0) y0 = ys[i]; if (ys[i] > y1) y1 = ys[i]; if (xs[i] < x0) x0 = xs[i]; if (xs[i] > x1) x1 = xs[i]; }
    }
    // One piece: by where its middle is, smoothly (pieces slide between the middle and the sides).
    // Pieces that belong together must be placed alike (a line of text is a draw per font sheet,
    // "Nint" "endo"; a number's outlines and fills; the title's logo, built of several pictures and
    // a tail), and which belong together is only known once all are drawn. So the frame's pieces
    // are gathered into groups of touching boxes, and a piece is placed as the group that it
    // touches in the LAST frame's result was: by that whole group's middle. A piece that touches
    // none (the first frame of something new) goes by its own middle.
    static WBox cur[96];
    static unsigned ncur, wframe = ~0u;
#define last g_wlast
#define nlast g_nwlast
    extern unsigned msr_top_swaps(void);
    extern int interp_replaying;
#define WTOUCH(a, b) ((((a).x0 > (b).x0 ? (a).x0 : (b).x0) - ((a).x1 < (b).x1 ? (a).x1 : (b).x1)) <= 0.06f && (((a).y0 > (b).y0 ? (a).y0 : (b).y0) - ((a).y1 < (b).y1 ? (a).y1 : (b).y1)) <= 0.04f)
// A corner HUD element: all of it in the outer part of one side and not wide. It is placed from that
// side's edge; everything else stays with the middle. (Placing by degrees, by how far out a piece
// was, opened seams in things made of several draws: a wipe's parts, the logo. User, 11-15.)
#define WWEIGHT(y0_, y1_, w_) do { (w_) = ((y1_) - (y0_)) > 0.45f ? 0.f : (y0_) >= 0.55f ? 1.f : (y1_) <= -0.55f ? -1.f : 0.f; } while (0)
    if (wframe != msr_top_swaps()) {   // a new frame: the finished one's groups, each with its place
        wframe = msr_top_swaps();
        for (unsigned g = 0; g < ncur; g++) WWEIGHT(cur[g].y0, cur[g].y1, cur[g].w);
        memcpy(last, cur, sizeof(WBox) * ncur);
        nlast = ncur;
        ncur = 0;
    }
    // Pieces at both sides and none across the middle: corner HUD pieces of both sides in one draw (4:
    // drawn once per side, each from its own edge), unless a side touches something placed with the
    // middle: then it is the ends of a centred thing. A line of text is a draw per font sheet, and the
    // Mystery Box's "Did you get the Star Medal?" has its "D" and "?" alone in one: they were moved to
    // the edges, away from the rest of the line ("D  id ... Medal  ?". Tester, 11-30).
    if (both) {
        int joined = 0;
        for (int s = 0; s < 2 && !joined; s++) {
            for (unsigned g = 0; g < nlast && !joined; g++) if (last[g].w == 0 && WTOUCH(side[s], last[g])) joined = 1;
            for (unsigned g = 0; g < ncur && !joined; g++) {
                float cw; WWEIGHT(cur[g].y0, cur[g].y1, cw);
                if (cw == 0 && WTOUCH(side[s], cur[g])) joined = 1;
            }
        }
        if (!joined) return 4;
        static int said;
        if (!said) { said = 1; msr_receipt("widescreen: a draw with pieces at both sides kept with the middle (the ends of a centred line)"); }
    }
    WBox me = {y0, y1, x0, x1, 0};
    WWEIGHT(y0, y1, me.w);
    float w = me.w;
    for (unsigned g = 0; g < nlast; g++) if (WTOUCH(me, last[g])) { w = last[g].w; break; }
    if (!interp_replaying) {   // into this frame's groups: every group it touches becomes one with it
        int home = -1;
        for (unsigned g = 0; g < ncur; g++) {
            if (!WTOUCH(me, cur[g])) continue;
            if (home < 0) home = (int)g;
            else {   // a second group touched: merged into the first, the last one takes its slot
                if (cur[g].y0 < cur[home].y0) cur[home].y0 = cur[g].y0; if (cur[g].y1 > cur[home].y1) cur[home].y1 = cur[g].y1;
                if (cur[g].x0 < cur[home].x0) cur[home].x0 = cur[g].x0; if (cur[g].x1 > cur[home].x1) cur[home].x1 = cur[g].x1;
                cur[g] = cur[--ncur];
                g--;
            }
        }
        if (home >= 0) {
            if (y0 < cur[home].y0) cur[home].y0 = y0; if (y1 > cur[home].y1) cur[home].y1 = y1;
            if (x0 < cur[home].x0) cur[home].x0 = x0; if (x1 > cur[home].x1) cur[home].x1 = x1;
        } else if (ncur < 96) cur[ncur++] = me;
    }
#undef WTOUCH
#undef WWEIGHT
#undef last
#undef nlast
    if (w == 0) return 0;
    pica_wide_weight = w;
    return 5;
}

// Widescreen: how far to the side a draw of any size sits (-1 to 1, as pica_wide_weight), from up
// to 48 of its vertices: a 3D item shown inside a 2D HUD ring (the World map's item box) moves out
// with the ring.
float pica_draw_side_weight(int indexed) {
    const u32* r = g_pica.reg;
    u32 n = r[0x228], first = r[0x22A], ib = r[0x227];
    u8* idx = indexed ? pica_ptr((r[0x200] << 3) + (ib & 0x0FFFFFFF)) : 0;
    if (!n || (indexed && !idx)) return 0;
    u32 step = n > 48 ? n / 48 : 1;
    float y0 = 9, y1 = -9, x0 = 9, x1 = -9;
    for (u32 i = 0; i < n; i += step) {
        u32 index;
        if (!indexed) index = first + i;
        else if (ib >> 31) { u16 t; memcpy(&t, idx + 2 * i, 2); index = t; }
        else index = idx[i];
        PicaVertex v;
        shade(index, &v);
        if (!(v.pos.w > 1e-6f)) return 0;
        float y = v.pos.y / v.pos.w;
        float x = v.pos.x / v.pos.w;
        if (y < y0) y0 = y;
        if (y > y1) y1 = y;
        if (x < x0) x0 = x;
        if (x > x1) x1 = x;
    }
    float c = (y0 + y1) * 0.5f, cx = (x0 + x1) * 0.5f;
    if (y1 - y0 > 0.45f) return 0;
    // inside a 2D HUD piece (the ring): placed exactly as that piece's group was, whatever rule
    // placed it (the smallest group around the item's middle); else by its own middle
    int in = -1;
    for (unsigned g = 0; g < g_nwlast; g++) {
        const WBox* b = &g_wlast[g];
        if (c < b->y0 || c > b->y1 || cx < b->x0 || cx > b->x1) continue;
        if (in < 0 || (b->y1 - b->y0) * (b->x1 - b->x0) < (g_wlast[in].y1 - g_wlast[in].y0) * (g_wlast[in].x1 - g_wlast[in].x0)) in = (int)g;
    }
    if (in >= 0) return g_wlast[in].w;
    return c >= 0.6f ? 1.f : c <= -0.6f ? -1.f : 0.f;
}
static void draw_inner(int indexed) {
    const u32* r = g_pica.reg;
    tex_dump(r);
#ifndef __SWITCH__
    if (getenv("MSR_WORLDLOG")) {   // probe: how many draws the widescreen rule takes for the world camera's
        static unsigned w, o, last; extern u64 sched_now_ns(void);
        if (pica_world_draw()) w++; else {
            o++;
            static u64 ks[64]; static unsigned nk;
            u64 k = pica_vs_key(); int seen = 0;
            for (unsigned i = 0; i < nk; i++) if (ks[i] == k) seen = 1;
            { extern volatile float msr_world_xs; int pica_vs_reads(unsigned); static unsigned na, nb, nl; float v = g_pica.vs.f[87].x, xs = msr_world_xs;
              float d = (v < 0 ? -v : v) - xs; int m = xs > 0 && d < xs * 1e-4f && d > -xs * 1e-4f;
              if (m) { nb++; static u64 kb[32]; static unsigned nkb; int sn = 0; for (unsigned i = 0; i < nkb; i++) if (kb[i] == k) sn = 1;
                  if (!sn && nkb < 32) { kb[nkb++] = k; int pica_vs_reads_any(unsigned); msr_log("worldlog: matched-unread vs %016llX entry %03X any87 %d direct86-89 %d%d%d%d verts %u", (unsigned long long)k, r[0x2BA] & 0xFFF, pica_vs_reads_any(87), pica_vs_reads(86), pica_vs_reads(87), pica_vs_reads(88), pica_vs_reads(89), r[0x228]); } }
              else { na++; if (nl < 40 && xs > 0) { nl++; msr_log("worldlog: nomatch c86 %g %g %g %g c87 %g %g %g %g c88 %g %g %g %g vs %016llX tgt %08X vp %08X", g_pica.vs.f[86].x, g_pica.vs.f[86].y, g_pica.vs.f[86].z, g_pica.vs.f[86].w, v, g_pica.vs.f[87].y, g_pica.vs.f[87].z, g_pica.vs.f[87].w, g_pica.vs.f[88].x, g_pica.vs.f[88].y, g_pica.vs.f[88].z, g_pica.vs.f[88].w, (unsigned long long)k, r[0x11D] << 3, r[0x41]); } }
              if ((na + nb) % 3000 == 0) msr_log("worldlog: others: c87 differs %u, matches but not read %u", na, nb); }
            if (!seen && nk < 64) { ks[nk++] = k; extern volatile float msr_world_xs; int pica_vs_reads(unsigned);
                msr_log("worldlog: other vs %016llX entry %03X c87 %g %g %g %g (xs %g) direct87 %d tgt %08X", (unsigned long long)k, r[0x2BA] & 0xFFF,
                        g_pica.vs.f[87].x, g_pica.vs.f[87].y, g_pica.vs.f[87].z, g_pica.vs.f[87].w, msr_world_xs, pica_vs_reads(87), r[0x11D] << 3); }
        }
        unsigned s = (unsigned)(sched_now_ns() / 1000000000ull);
        if (s != last) { last = s; msr_log("worldlog: %us world %u other %u", s, w, o); w = o = 0; }
    }
#endif
#ifndef __SWITCH__
    {   // probe (MSR_TGTLOG): each render target as it is first drawn into, and how many draws it got
        static int tl = -1; if (tl < 0) tl = getenv("MSR_TGTLOG") != 0;
        if (tl) {
            static struct { u32 a, dim; unsigned n, planned; } t[48]; static unsigned nt, tick; unsigned i;
            u32 a2 = r[0x11D] << 3, dim = r[0x11E];
            for (i = 0; i < nt; i++) if (t[i].a == a2 && t[i].dim == dim) break;
            if (i == nt && nt < 48) { nt++; t[i].a = a2; t[i].dim = dim; extern u64 sched_now_ns(void);
                msr_log("tgtlog: new target %08X %ux%u fmt %u depth %08X at %us (%u verts, tex0 %08X %ux%u)", a2, dim & 0x7FF, ((dim >> 12) & 0x3FF) + 1, (r[0x117] >> 16) & 7, r[0x11C] << 3,
                        (unsigned)(sched_now_ns() / 1000000000ull), r[0x228], r[0x85] << 3, r[0x82] >> 16, r[0x82] & 0x7FF); }
            if (i < nt) t[i].n++;
            if ((dim & 0x7FF) < 200) {   // a small target (the Mii icons): every draw, and the picture after it
                static unsigned nd;
                if (!nd) {
                    void* bt[48];
#ifdef _WIN32
                    int nb = CaptureStackBackTrace(0, 48, bt, NULL);
#else
                    extern int backtrace(void**, int);
                    int nb = backtrace(bt, 48);
#endif
                    extern int main(int, char**);
                    for (int q = 0; q < nb; q++)
                        msr_log("tgtlog: bt %d: main%+lld", q, (long long)((intptr_t)bt[q] - (intptr_t)main));
                }
                if (nd < 60) { nd++;
                    msr_log("tgtlog: draw %u into %08X: %u verts prim %X idx %d, tex on %X: %08X %ux%u fmt %u | %08X %ux%u fmt %u | %08X fmt %u; blend %08X logic %X alphatest %08X depth %08X mask(0x107) %08X stencil %08X cull %X vp %g %g; fb fmt %08X; tev0 %08X %08X %08X %08X tev1 %08X %08X %08X tev5 %08X %08X %08X",
                        nd, a2, r[0x228], r[0x25E], indexed, r[0x80] & 7, r[0x85] << 3, r[0x82] >> 16, r[0x82] & 0x7FF, r[0x8E] & 15, r[0x95] << 3, r[0x92] >> 16, r[0x92] & 0x7FF, r[0x96] & 15, r[0x9D] << 3, r[0x9E] & 15,
                        r[0x101], r[0x102], r[0x104], r[0x107], r[0x107], r[0x105], r[0x40], pica_f24(r[0x41]), pica_f24(r[0x43]), r[0x117],
                        r[0xC0], r[0xC1], r[0xC2], r[0xC3], r[0xC8], r[0xC9], r[0xCA], r[0xF8], r[0xF9], r[0xFA]); }
                if ((r[0x80] & 1) && nd <= 60) { char nm[64]; snprintf(nm, sizeof nm, "tex_%02u_%08X_%ux%u_f%u.bin", nd, r[0x85] << 3, r[0x82] >> 16, r[0x82] & 0x7FF, r[0x8E] & 15);
                    u8* m = pica_ptr(r[0x85] << 3); FILE* f = m ? fopen(nm, "wb") : 0; if (f) { fwrite(m, 1, 16384, f); fclose(f); }
                    msr_log("tgtlog:   tex0 params %08X lod %08X border %08X; texenv buffer %08X; first uv %g %g", r[0x83], r[0x84], r[0x81], r[0xE0], 0.0, 0.0); }
                msr_tgt_pending_a = a2; msr_tgt_pending_dim = dim;
            }
            else if (msr_tgt_pending_a) {   // the next draw elsewhere: the small target is finished for now
                static unsigned dumps;
                if (dumps < 12) { char nm[64]; snprintf(nm, sizeof nm, "tgt_%02u_%08X.bin", dumps++, msr_tgt_pending_a);
                    u8* m = pica_ptr(msr_tgt_pending_a); FILE* f = m ? fopen(nm, "wb") : 0;
                    if (f) { fwrite(m, 1, (msr_tgt_pending_dim & 0x7FF) * (((msr_tgt_pending_dim >> 12) & 0x3FF) + 1) * 4, f); fclose(f); msr_log("tgtlog: wrote %s", nm); } }
                msr_tgt_pending_a = 0;
            }
            if (++tick % 50000 == 0) for (i = 0; i < nt; i++) msr_log("tgtlog: target %08X %ux%u: %u draws, %u drawn", t[i].a, t[i].dim & 0x7FF, ((t[i].dim >> 12) & 0x3FF) + 1, t[i].n, t[i].planned);
        }
    }
#endif
#ifndef __SWITCH__
    {   // probe (MSR_TEX2DUMP=second texture's address, hex): the first draw using it: its state, and both textures' bytes
        static u32 want = 1; static int done;
        if (want == 1) want = getenv("MSR_TEX2DUMP") ? (u32)strtoul(getenv("MSR_TEX2DUMP"), 0, 16) : 0;
        extern u64 sched_now_ns(void);
        if (want && !done && (r[0x95] << 3) == want && sched_now_ns() / 1000000000ull >= 47) {
            done = 1;
            msr_log("tex2dump: verts %u tex on %X; tex0 %08X %ux%u fmt %u par %08X lod %08X; tex1 %08X %ux%u fmt %u par %08X lod %08X; blend %08X alpha %08X depth %08X; lighting %X; texcoord cfg(0x80) %08X",
                    r[0x228], r[0x80] & 7, r[0x85] << 3, r[0x82] >> 16, r[0x82] & 0x7FF, r[0x8E] & 15, r[0x83], r[0x84], r[0x95] << 3, r[0x92] >> 16, r[0x92] & 0x7FF, r[0x96] & 15, r[0x93], r[0x94], r[0x101], r[0x104], r[0x107], r[0x8F], r[0x80]);
            for (int st = 0; st < 6; st++) { static const u32 b[6] = {0xC0, 0xC8, 0xD0, 0xD8, 0xF0, 0xF8};
                msr_log("tex2dump:   tev%d src %08X op %08X comb %08X const %08X scale %08X", st, r[b[st]], r[b[st] + 1], r[b[st] + 2], r[b[st] + 3], r[b[st] + 4]); }
            msr_log("tex2dump:   tev buffer %08X %08X", r[0xE0], r[0xFD]);
            msr_log("tex2dump:   lighting: 1C0 %08X 1C2 %08X 1C3 %08X 1C4 %08X 1C6 %08X abs(1D0) %08X inputs(1D1) %08X scales(1D2) %08X perm(1D9) %08X", r[0x1C0], r[0x1C2], r[0x1C3], r[0x1C4], r[0x1C6], r[0x1D0], r[0x1D1], r[0x1D2], r[0x1D9]);
            { u32 num = r[0x1D9] & 7; const u32* b = r + 0x140 + 0x10 * num;
              msr_log("tex2dump:   light %u: spec0 %08X spec1 %08X diff %08X amb %08X pos %08X %08X spot %08X %08X cfg %08X att %08X %08X", num, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7], b[9], b[10], b[11]); }
            { 
              for (int t = 0; t < 7; t++) { char buf[700]; int q = 0;
                  for (int e = 0; e < 256; e += 16) q += snprintf(buf + q, sizeof buf - q, " %.3f/%+.4f", pica_lut[t][e][0], pica_lut[t][e][1]);
                  q += snprintf(buf + q, sizeof buf - q, " | last %.3f/%+.4f", pica_lut[t][255][0], pica_lut[t][255][1]);
                  msr_log("tex2dump:   lut %d:%s", t, buf); }
              FILE* f = fopen("lut.bin", "wb"); if (f) { fwrite(pica_lut, 1, sizeof(float) * 24 * 256 * 2, f); fclose(f); } }
            for (int u = 0; u < 2; u++) { u32 a2 = u ? r[0x95] << 3 : r[0x85] << 3; u32 dm = u ? r[0x92] : r[0x82]; char nm[64]; snprintf(nm, sizeof nm, "t%d_%ux%u_f%u.bin", u, dm >> 16, dm & 0x7FF, (u ? r[0x96] : r[0x8E]) & 15);
                u8* m = pica_ptr(a2); FILE* f = m ? fopen(nm, "wb") : 0; if (f) { fwrite(m, 1, (dm >> 16) * (dm & 0x7FF) * 4, f); fclose(f); } }
        }
    }
#endif
#ifndef __SWITCH__
    {   // probe (MSR_STLOG): each distinct stencil setup among the draws
        static int sl = -1; if (sl < 0) sl = getenv("MSR_STLOG") != 0;
        if (sl && (r[0x105] & 1)) {
            static struct { u32 a, b, c, d, e; unsigned n; } t[64]; static unsigned nt; unsigned i;
            for (i = 0; i < nt; i++) if (t[i].a == r[0x105] && t[i].b == r[0x106] && t[i].c == r[0x107] && t[i].d == r[0x101] && t[i].e == (r[0x40] & 3)) break;
            if (i == nt && nt < 64) { nt++; t[i].a = r[0x105]; t[i].b = r[0x106]; t[i].c = r[0x107]; t[i].d = r[0x101]; t[i].e = r[0x40] & 3; extern u64 sched_now_ns(void);
                msr_log("stlog: at %us: stencil %08X ops %08X depth/mask %08X blend %08X blendcolor %08X cull %u write-enable(0x115) %X read(0x114) %X depthfmt %u target %08X verts %u tex %X alpha %08X offset %g scale %g",
                        (unsigned)(sched_now_ns() / 1000000000ull), r[0x105], r[0x106], r[0x107], r[0x101], r[0x103], r[0x40] & 3, r[0x115], r[0x114], r[0x116] & 3, r[0x11D] << 3, r[0x228], r[0x80] & 7, r[0x104], pica_f24(r[0x4E]), pica_f24(r[0x4D])); }
        }
    }
#endif
    u32 n = r[0x228], first = r[0x22A];
    if (n > MAX_DRAW) n = MAX_DRAW;
    g_pica.draws++;
    { extern int eye_draw_kind; eye_draw_kind = indexed ? 1 : 0; }
    if (!interp_replaying && !pica_plan_draw(n)) return;   // feeds no shown screen this frame
    rt_stats();
    if (pica_vs_dump_path) pica_vs_key();
    if (pica_fs_dump_path) pica_fs_key();
    if (pica_vs_check_hook) pica_vs_check_hook();
    { extern int msr_gx_trace(void);
      if (msr_gx_trace()) {
          const u32* q = g_pica.reg;
          msr_receipt("trace: draw %u verts to %08X (%ux%u fmt %u) depth %08X, tex0 %08X %ux%u fmt %u, tex1 %08X, tex2 %08X, on %X",
                      q[0x228], q[0x11D] << 3, q[0x11E] & 0x7FF, ((q[0x11E] >> 12) & 0x3FF) + 1, (q[0x117] >> 16) & 7,
                      q[0x11C] << 3, q[0x85] << 3, q[0x82] >> 16, q[0x82] & 0x7FF, q[0x8E] & 15, q[0x95] << 3, q[0x9D] << 3, q[0x80] & 7);
      } }
    if (pica_vtime < 0) pica_vtime = getenv("MSR_VTIME") ? 1 : 0;
    if (pica_vtime) vtime_draw(indexed);
    if (g_vfc < 0) g_vfc = getenv("MSR_VFETCH_CHECK") ? 1 : 0;
    if (g_vfc) vfetch_check(indexed);
    const float* spotlight = NULL;
#if defined(_WIN32) || defined(__SWITCH__)
    float offset[2];
#ifdef __SWITCH__
    // The hardware renderer draws the combined mask itself.
    if (!pica_draw_hook && spotlight_draw(r, n, offset)) spotlight = offset;
#else
    if (spotlight_draw(r, n, offset)) spotlight = offset;
#endif
#endif
    if (!spotlight && pica_draw_hook) { MSR_PERF_BEGIN(PERF_HOOK); int dn = pica_draw_hook(indexed); MSR_PERF_END(PERF_HOOK); if (dn) { g_pica.vertices += n; if (indexed) g_pica.draws_indexed++; return; } }
    if (indexed) g_pica.draws_indexed++;
    g_pica.vertices += n;
    if ((r[0x229] & 3) == 2) g_pica.gs_draws++;
    { extern int msr_draw_this_frame; if (!msr_draw_this_frame && (r[0x11E] & 0x7FF) == 240) return; }   // frame not saved: skip the vertex work too
    u32 ib = r[0x227];
    u8* idx = indexed ? pica_ptr((r[0x200] << 3) + (ib & 0x0FFFFFFF)) : 0;
    int wide = (ib >> 31) & 1;
#ifdef MSR_WINDOWS_FRONTEND
    if (indexed && ++g_cache_generation == 0) {
        memset(g_cache_tag, 0, sizeof g_cache_tag);
        g_cache_generation = 1;
    }
#else
    if (indexed) memset(g_cache_tag, 0xFF, sizeof g_cache_tag);
#endif
    for (u32 i = 0; i < n; i++) {
        u32 index;
        if (indexed) {
            if (!idx) return;
            if (wide) { u16 s; memcpy(&s, idx + 2 * i, 2); index = s; }
            else index = idx[i];
        } else index = first + i;
        u32 slot = index % CACHE;
#ifdef MSR_WINDOWS_FRONTEND
        u32 tag = g_cache_generation;
#else
        u32 tag = index;
#endif
        if (indexed && g_cache_tag[slot] == tag) { g_verts[i] = g_cache_v[slot]; continue; }
        { extern int pica_shader_trace; pica_shader_trace = g_pica.draws == 1 && i == 0;
          // MSR_TRACEDRAW=seconds,vertices: the shader of vertex 1 of the first such draw after then
          static int td = -1; static unsigned td_s, td_n;
          if (td < 0) { const char* e = getenv("MSR_TRACEDRAW"); td = e && sscanf(e, "%u,%u", &td_s, &td_n) == 2; }
          if (td == 1 && i == 1 && n == td_n) {
              extern u64 sched_now_ns(void);
              if (sched_now_ns() / 1000000000ull >= td_s) {
                  td = 2; pica_shader_trace = 1;
                  Vec4 in[16]; memset(in, 0, sizeof in); pica_load_attributes(index, in);
                  msr_log("tracedraw: index %u, attr base %08X fmt %08X %08X", index, r[0x200] << 3, r[0x201], r[0x202]);
                  for (int l = 0; l < 12; l++) if (r[0x205 + 3 * l] >> 28) msr_log("tracedraw:   loader %d off %08X ids %08X %08X", l, r[0x203 + 3 * l], r[0x204 + 3 * l], r[0x205 + 3 * l]);
                  for (int k = 0; k < 12; k++) msr_log("tracedraw:   in%d %g %g %g %g", k, in[k].x, in[k].y, in[k].z, in[k].w);
                  msr_log("tracedraw:   input map %08X %08X count %u", r[0x2BB], r[0x2BC], (r[0x2B9] & 15) + 1);
              }
          } }
        shade(index, &g_verts[i]);
        { extern int pica_shader_trace; if (pica_shader_trace) {
            for (int k = 0; k < 96; k++) msr_log("  c%d = %g %g %g %g", k, g_pica.vs.f[k].x, g_pica.vs.f[k].y, g_pica.vs.f[k].z, g_pica.vs.f[k].w);
            msr_log("  ints %08X %08X %08X %08X bools %X entry %X", g_pica.reg[0x2B1], g_pica.reg[0x2B2], g_pica.reg[0x2B3], g_pica.reg[0x2B4], g_pica.reg[0x2B0], g_pica.reg[0x2BA]);
            pica_shader_trace = 0; } }
        if (indexed) { g_cache_tag[slot] = tag; g_cache_v[slot] = g_verts[i]; }
    }
#ifndef __SWITCH__
    {   // probe (MSR_FULLLOG): top-screen draws outside the world camera, how much of the screen they cover
        static int fl = -1; if (fl < 0) fl = getenv("MSR_FULLLOG") != 0;
        if (fl && (r[0x11E] & 0x7FF) == 240 && ((r[0x11E] >> 12) & 0x3FF) + 1 == 400 && !pica_world_draw() && n) {
            float pvh = pica_f24(r[0x43]); s32 pvy = (s32)((r[0x68] >> 16) << 22) >> 22;
            if (pvy == 0 && 2 * pvh > 399.5f) {
                float x0 = 9, x1 = -9, y0 = 9, y1 = -9; int bad = 0;
                for (u32 i = 0; i < n; i++) { float w = g_verts[i].pos.w; if (!(w > 1e-6f)) { bad = 1; continue; }
                    float x = g_verts[i].pos.x / w, y = g_verts[i].pos.y / w;
                    if (x < x0) x0 = x; if (x > x1) x1 = x; if (y < y0) y0 = y; if (y > y1) y1 = y; }
                int cover = !bad && x0 <= -0.999f && x1 >= 0.999f && y0 <= -0.999f && y1 >= 0.999f;
                int wide = y0 <= -0.95f || y1 >= 0.95f;   // reaches a side edge of the screen (clip y is the screen's width)
                static struct { u64 k; int c, w; u32 n, t; unsigned cnt; } e[256]; static unsigned ne, tick;
                u64 k = pica_vs_key(); u32 t0 = (r[0x80] & 1) ? r[0x85] << 3 : 0; unsigned i;
                for (i = 0; i < ne; i++) if (e[i].k == k && e[i].c == cover && e[i].w == wide && e[i].n == n) break;
                if (i == ne && ne < 256) { ne++; e[i].k = k; e[i].c = cover; e[i].w = wide; e[i].n = n; e[i].t = t0; extern u64 sched_now_ns(void);
                    msr_log("fulllog: new at %us: vs %016llX verts %u cover %d edge %d ndc x %.3f..%.3f y %.3f..%.3f tex0 %08X %ux%u depth %d blend %08X c87 %g",
                            (unsigned)(sched_now_ns() / 1000000000ull), (unsigned long long)k, n, cover, wide, x0, x1, y0, y1, t0, r[0x82] >> 16, r[0x82] & 0x7FF, r[0x107] & 1, r[0x101], g_pica.vs.f[87].x); }
                if (i < ne) e[i].cnt++;
                if (++tick % 20000 == 0) for (i = 0; i < ne; i++) if (e[i].c || e[i].w) msr_log("fulllog: sum vs %016llX verts %u cover %d edge %d: %u draws", (unsigned long long)e[i].k, e[i].n, e[i].c, e[i].w, e[i].cnt);
            }
        }
    }
#endif
    if (g_pica.draws <= 40) {
        Vec4 in[16];
        memset(in, 0, sizeof in);
        pica_load_attributes(indexed ? 0 : first, in);
        msr_log("draw %u: %u vertices, prim %X, in0 %g %g %g %g in1 %g %g %g %g -> pos %g %g %g %g color %g %g %g %g uv %g %g",
                g_pica.draws, n, r[0x25E], in[0].x, in[0].y, in[0].z, in[0].w, in[1].x, in[1].y, in[1].z, in[1].w,
                g_verts[0].pos.x, g_verts[0].pos.y, g_verts[0].pos.z, g_verts[0].pos.w,
                g_verts[0].color.x, g_verts[0].color.y, g_verts[0].color.z, g_verts[0].color.w, g_verts[0].uv0[0], g_verts[0].uv0[1]);
    }
    assemble_and_draw(g_verts, n, spotlight);
}

// Immediate mode: attributes written through GPUREG_FIXEDATTRIB_DATA with index 0xF.
static unsigned g_imm_n;
#define IMM_KEEP 512
int pica_draw_no_rec;
static Vec4 g_imm_in[IMM_KEEP][12];   // the vertices as given, for the GPU renderer (imm_as_arrays)
// Immediate-mode vertices drawn by the GPU renderer (pica_draw_hook): they are written out as an
// ordinary vertex buffer of floats, outside the game's memory, the vertex registers point at it for
// one DRAWARRAYS and are put back. (SM3DL's Mii library draws a Mii's face textures this way; only
// the reference renderer drew immediate mode, and on the Switch those textures stayed unfilled.)
#define IMM_VADDR 0x1BFE0000u   // guest window, past the linear heap: physical 0x27FE0000
static int imm_as_arrays(void) {
    if (!pica_draw_hook || !g_imm_n || g_imm_n > IMM_KEEP) return 0;
    static int mapped;
    if (!mapped) { extern int msr_mem_commit(u32, u32); mapped = msr_mem_commit(IMM_VADDR, 0x20000) ? 1 : -1; }
    if (mapped < 0) return 0;
    u32* r = g_pica.reg;
    u32 count = (r[0x242] & 0xF) + 1;
    if (count > 12) count = 12;
    u32 stride = 16 * count;
    if (g_imm_n * stride > 0x20000) return 0;
    for (u32 v = 0; v < g_imm_n; v++) memcpy(g_mem + IMM_VADDR + v * stride, g_imm_in[v], stride);
    static const u16 regs[] = {0x200, 0x201, 0x202, 0x203, 0x204, 0x205, 0x208, 0x20B, 0x20E, 0x211, 0x214, 0x217, 0x21A, 0x21D, 0x220, 0x223, 0x226, 0x228, 0x22A};
    u32 keep[sizeof regs / sizeof regs[0]];
    for (unsigned k = 0; k < sizeof regs / sizeof regs[0]; k++) keep[k] = r[regs[k]];
    r[0x200] = (IMM_VADDR - 0x14000000u + 0x20000000u) >> 3;
    r[0x201] = 0xFFFFFFFFu;                              // every attribute: 4 floats
    r[0x202] = 0xFFFFu | ((count - 1) << 28);            // none fixed
    r[0x203] = 0;
    r[0x204] = 0x76543210u;
    r[0x205] = (count << 28) | (stride << 16) | 0xBA98u;
    for (int l = 1; l < 12; l++) r[0x205 + 3 * l] = 0;
    r[0x228] = g_imm_n;
    r[0x22A] = 0;
    pica_draw_no_rec = 1;
    int done = pica_draw_hook(0);
    pica_draw_no_rec = 0;
    for (unsigned k = 0; k < sizeof regs / sizeof regs[0]; k++) r[regs[k]] = keep[k];
    if (done) { g_pica.draws++; g_pica.vertices += g_imm_n; }
    { static unsigned nl; if (nl < 2) { nl++; msr_receipt("gpu: immediate-mode draw, %u vertices of %u attributes into %08X %ux%u fmt %u, tex0 %08X on %X: %s", g_imm_n, count, r[0x11D] << 3, r[0x11E] & 0x7FF, ((r[0x11E] >> 12) & 0x3FF) + 1, (r[0x117] >> 16) & 7, r[0x85] << 3, r[0x80] & 7, done ? "drawn" : "left to the reference renderer"); } }
    return done;
}
static void immediate_vertex(void) {
    Vec4 in[16], o[16];
    memset(in, 0, sizeof in);
    memset(o, 0, sizeof o);
    u32 count = (g_pica.reg[0x242] & 0xF) + 1;
    {   // attribute a goes to the shader input register the permutation names, as for vertex arrays
        // (SM3DL's Mii face textures: positions to v0, texture coordinates to v2)
        u64 perm = (u64)g_pica.reg[0x2BB] | ((u64)g_pica.reg[0x2BC] << 32);
        for (u32 a = 0; a < count && a < 12; a++) in[(perm >> (4 * a)) & 0xF] = g_pica.immediate[a];
    }
    if (g_imm_n < IMM_KEEP) for (u32 a = 0; a < count && a < 12; a++) g_imm_in[g_imm_n][a] = g_pica.immediate[a];
    pica_shader_run(&g_pica.vs, g_pica.reg + 0x2B0, in, o);
    if (g_imm_n < MAX_DRAW) pica_map_outputs(o, &g_verts[g_imm_n++]);
    g_pica.immediate_vertices++;
}

static void flush_immediate(void) {
    if (!g_imm_n) return;
    { extern int eye_draw_kind; eye_draw_kind = 2; }
    int run_ = pica_plan_draw(g_imm_n);
    { static unsigned nl; if (nl < 30 && (g_pica.reg[0x11E] & 0x7FF) < 200) { nl++;
        msr_log("immediate: %u vertices into %08X %ux%u fmt %u, prim %X, run %d; v0 %g %g %g %g v1 %g %g v2 %g %g v3 %g %g color %g %g %g %g", g_imm_n, g_pica.reg[0x11D] << 3, g_pica.reg[0x11E] & 0x7FF, ((g_pica.reg[0x11E] >> 12) & 0x3FF) + 1, (g_pica.reg[0x117] >> 16) & 7, g_pica.reg[0x25E], run_,
                g_verts[0].pos.x, g_verts[0].pos.y, g_verts[0].pos.z, g_verts[0].pos.w, g_verts[1].pos.x, g_verts[1].pos.y, g_verts[2].pos.x, g_verts[2].pos.y, g_verts[3].pos.x, g_verts[3].pos.y,
                g_verts[0].color.x, g_verts[0].color.y, g_verts[0].color.z, g_verts[0].color.w); } }
    if (!run_) { g_imm_n = 0; return; }
    if (!imm_as_arrays()) assemble_and_draw(g_verts, g_imm_n, NULL);
    eye_draw_done();
    g_imm_n = 0;
}

// ---- register writes ----------------------------------------------------------------------------

static int g_jump;
static u32 g_jump_addr, g_jump_size;

unsigned long long pica_words[4];   // meter: register words run, by kind: other, float uniforms, shader program, lighting tables
static void write_reg(u32 id, u32 value, u32 mask) {
    static const u32 k_bytes[16] = {
        0, 0xFF, 0xFF00, 0xFFFF, 0xFF0000, 0xFF00FF, 0xFFFF00, 0xFFFFFF, 0xFF000000u, 0xFF0000FFu,
        0xFF00FF00u, 0xFF00FFFFu, 0xFFFF0000u, 0xFFFF00FFu, 0xFFFFFF00u, 0xFFFFFFFFu};
    if (id >= PICA_REGS) return;
    u32 bits = k_bytes[mask & 0xF];
    u32* r = g_pica.reg;
    if (id != 0x233 && id != 0x234 && id != 0x235) flush_immediate();
    r[id] = (r[id] & ~bits) | (value & bits);
    value = r[id];
    ShaderUnit* u = id >= 0x2B0 ? &g_pica.vs : &g_pica.gs;
    u32 off = id >= 0x2B0 ? id - 0x2B0 : id - 0x280;
    int shader_block = (id >= 0x280 && id < 0x2AE) || (id >= 0x2B0 && id < 0x2DE);
    int mirror = id >= 0x2B0 && !(r[0x244] & 1);   // the geometry unit takes the vertex unit's uploads
    if (shader_block) {
        pica_words[off >= 0x11 && off <= 0x18 ? 1 : (off >= 0x1C && off <= 0x23) || (off >= 0x26 && off <= 0x2D) ? 2 : 0]++;
        switch (off) {
        case 0x10: u->f_index = value & 0x7F; u->f_wide = value >> 31; u->f_pos = 0; return;
        case 0x11: case 0x12: case 0x13: case 0x14: case 0x15: case 0x16: case 0x17: case 0x18:
            uniform_word(u, value);
            return;
        case 0x1B: u->program_pos = value & 0xFFF; if (mirror) g_pica.gs.program_pos = u->program_pos; return;
        case 0x1C: case 0x1D: case 0x1E: case 0x1F: case 0x20: case 0x21: case 0x22: case 0x23:
            pica_program_version++;
            if (u->program_pos < 4096) u->program[u->program_pos++] = value;
            if (mirror && g_pica.gs.program_pos < 4096) g_pica.gs.program[g_pica.gs.program_pos++] = value;
            return;
        case 0x25: u->swizzle_pos = value & 0x7F; if (mirror) g_pica.gs.swizzle_pos = u->swizzle_pos; return;
        case 0x26: case 0x27: case 0x28: case 0x29: case 0x2A: case 0x2B: case 0x2C: case 0x2D:
            pica_program_version++;
            if (u->swizzle_pos < 128) u->swizzle[u->swizzle_pos++] = value;
            if (mirror && g_pica.gs.swizzle_pos < 128) g_pica.gs.swizzle[g_pica.gs.swizzle_pos++] = value;
            return;
        }
        return;
    }
    if (id >= 0x1C8 && id <= 0x1CF) { void pica_light_lut_write(u32 v); pica_words[3]++; pica_light_lut_write(value); return; }
    pica_words[0]++;
    if (id >= 0xE8 && id <= 0xEF) { void pica_fog_lut_write(u32 v); pica_fog_lut_write(value); return; }
    switch (id) {
    case 0x22E: draw(0); return;   // DRAWARRAYS
    case 0x22F: draw(1); return;   // DRAWELEMENTS
    case 0x232: g_pica.fixed_index = value & 0xF; g_pica.fixed_pos = 0; return;
    case 0x233: case 0x234: case 0x235:
        g_pica.fixed_stage[g_pica.fixed_pos++] = value;
        if (g_pica.fixed_pos == 3) {
            g_pica.fixed_pos = 0;
            Vec4 v = unpack_f24x4(g_pica.fixed_stage);
            if (g_pica.fixed_index == 0xF) {
                static u32 imm_attr;
                g_pica.immediate[imm_attr++] = v;
                if (imm_attr > (g_pica.reg[0x242] & 0xF)) { imm_attr = 0; immediate_vertex(); }
            } else {
                g_pica.fixed_attr[g_pica.fixed_index] = v;
                g_pica.fixed_index++;
            }
        }
        return;
    case 0x23C: case 0x23D: {   // CMDBUF_JUMP0/1
        int k = id - 0x23C;
        g_jump = 1;
        g_jump_size = r[0x238 + k] << 3;
        g_jump_addr = r[0x23A + k] << 3;
        return;
    }
    }
}

void pica_summary(void) {
    extern unsigned msr_sw_triangles;
    msr_receipt("gpu: %u command lists, %u draws (%u indexed, %u with a geometry shader), %u vertices, "
                "%u immediate vertices, %u triangles rasterized", g_pica.lists, g_pica.draws, g_pica.draws_indexed,
                g_pica.gs_draws, g_pica.vertices, g_pica.immediate_vertices, msr_sw_triangles);
    pica_rt_summary();
    msr_perf_report(0);
#ifdef MSR_WINDOWS_FRONTEND
    { void msr_vk_report(void); msr_vk_report(); }
#endif
    { extern void (*pica_vs_check_hook)(void); void vs_check_summary(void) __attribute__((weak));
      if (pica_vs_check_hook && vs_check_summary) vs_check_summary(); }
}

void pica_run_list(u32 vaddr, u32 size) {
    g_pica.lists++;
    const u8* base = g_mem + vaddr;
    u32 n = size / 4, i = 0, jumps = 0;
    while (i + 1 < n) {
        u32 data, hdr;
        memcpy(&data, base + 4 * i, 4);
        memcpy(&hdr, base + 4 * i + 4, 4);
        i += 2;
        u32 id = hdr & 0xFFFF, mask = (hdr >> 16) & 0xF, extra = (hdr >> 20) & 0xFF, cons = hdr >> 31;
        if (id >= PICA_REGS) break;
        // Fast paths for whole commands (all bytes written, no immediate-mode vertices waiting, the
        // data inside the list): what write_reg does for them, without its tests for every word.
        if (mask == 0xF && !g_imm_n && i + extra <= n) {
            u32 last = cons ? id + extra : id;
            if (id >= 0x1C8 && last <= 0x1CF) {   // lighting table words
                void pica_light_lut_words(const u8* p, u32 count);
                u32 w;
                g_pica.reg[id] = data;
                pica_light_lut_words((const u8*)&data, 1);
                if (extra) {
                    pica_light_lut_words(base + 4 * i, extra);
                    if (cons) for (u32 k = 0; k < extra; k++) { memcpy(&w, base + 4 * (i + k), 4); g_pica.reg[id + 1 + k] = w; }
                    else { memcpy(&w, base + 4 * (i + extra - 1), 4); g_pica.reg[id] = w; }
                }
                pica_words[3] += 1 + extra;
                i += extra;
                if (extra & 1) i++;
                continue;
            }
            if (id >= 0x2C0 && last <= 0x2C8 && (id != 0x2C0 || cons || !extra)) {   // the vertex shader's float uniform words (after their index, 0x2C0)
                u32 w;
                write_reg(id, data, mask);
                for (u32 k = 0; k < extra; k++) { memcpy(&w, base + 4 * (i + k), 4); g_pica.reg[cons ? id + 1 + k : id] = w; uniform_word(&g_pica.vs, w); }
                pica_words[1] += 1 + extra;
                i += extra;
                if (extra & 1) i++;
                continue;
            }
            if (last < 0x22E && !(last >= 0xE8 && id <= 0xEF) && !(last >= 0x1C8 && id <= 0x1CF)) {   // registers that only hold their value
                u32 w;
                g_pica.reg[id] = data;
                for (u32 k = 0; k < extra; k++) { memcpy(&w, base + 4 * (i + k), 4); g_pica.reg[cons ? id + 1 + k : id] = w; }
                pica_words[0] += 1 + extra;
                i += extra;
                if (extra & 1) i++;
                continue;
            }
        }
        write_reg(id, data, mask);
        for (u32 k = 0; k < extra && i < n; k++, i++) {
            u32 w;
            memcpy(&w, base + 4 * i, 4);
            write_reg(cons ? id + 1 + k : id, w, mask);
        }
        if (extra & 1) i++;
        if (g_jump) {
            g_jump = 0;
            if (++jumps > 4096) break;
            u8* p = pica_ptr(g_jump_addr);
            if (!p) break;
            base = p;
            n = g_jump_size / 4;
            i = 0;
        }
    }
    flush_immediate();
}
