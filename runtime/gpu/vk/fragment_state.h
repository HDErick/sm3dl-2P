// CPU-side layout of the existing PICA fragment shader's std140 block.
#pragma once

typedef struct {
    u32 regs[352];
    float depth[4], tevc[6][4], bufcol[4], amb[4], lt[56][4];
} FragmentState;

static void rgba8(float* out, u32 v) {
    for (unsigned i = 0; i < 4; i++) out[i] = ((v >> (8 * i)) & 255) / 255.f;
}

static void color10(float* out, u32 v) {
    out[0] = ((v >> 20) & 1023) / 255.f;
    out[1] = ((v >> 10) & 1023) / 255.f;
    out[2] = (v & 1023) / 255.f;
    out[3] = 0;
}

static float light_float(u32 bits, u32 mantissa, u32 exponent) {
    u32 width = mantissa + exponent + 1;
    u32 sign = (bits >> (width - 1)) & 1;
    if (!(bits & ((1u << (width - 1)) - 1))) return sign ? -0.f : 0.f;
    u32 biased = (bits >> mantissa) & ((1u << exponent) - 1);
    biased = biased == (1u << exponent) - 1 ? 255 : biased + 128 - (1u << (exponent - 1));
    u32 value = (sign << 31) | (biased << 23) | ((bits & ((1u << mantissa) - 1)) << (23 - mantissa));
    float result;
    memcpy(&result, &value, sizeof result);
    return result;
}

static float fixed13(u32 value) {
    return (float)((s32)((value & 0x1fff) << 19) >> 19) / 2047.f;
}

static void fragment_state(FragmentState* state, const u32* r) {
    memcpy(state->regs, r + 0x80, sizeof state->regs);
    state->depth[0] = pica_f24(r[0x4d]);
    state->depth[1] = pica_f24(r[0x4e]);
    state->depth[2] = (r[0x6d] & 1) == 0;
    state->depth[3] = 0;
    for (unsigned i = 0; i < 6; i++) rgba8(state->tevc[i], r[(i < 4 ? 0xc0 + 8 * i : 0xf0 + 8 * (i - 4)) + 3]);
    rgba8(state->bufcol, r[0xfd]);
    color10(state->amb, r[0x1c0]);
    state->amb[3] = (float)((r[0x104] >> 8) & 255);
    if (!(r[0x8f] & 1)) return;
    for (unsigned i = 0; i < 8; i++) {
        const u32* b = r + 0x140 + 0x10 * i;
        float (*light)[4] = state->lt + 7 * i;
        for (unsigned j = 0; j < 4; j++) color10(light[j], b[j]);
        light[4][0] = light_float(b[4] & 65535, 10, 5);
        light[4][1] = light_float(b[4] >> 16, 10, 5);
        light[4][2] = light_float(b[5] & 65535, 10, 5);
        light[4][3] = 0;
        light[5][0] = fixed13(b[6]);
        light[5][1] = fixed13(b[6] >> 16);
        light[5][2] = fixed13(b[7]);
        light[5][3] = 0;
        light[6][0] = light_float(b[10] & 0xfffff, 12, 7);
        light[6][1] = light_float(b[11] & 0xfffff, 12, 7);
        light[6][2] = light[6][3] = 0;
    }
}
