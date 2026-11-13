// SM3DL-nx: smooth edges (port menu): FXAA on the top screen's picture as it goes to the output
// (main_nx.c present, instead of a plain copy). The well-known simple form of NVIDIA's FXAA: four
// diagonal neighbours give the local edge direction, two or four samples along it blend the edge,
// and a result outside the neighbourhood's brightness range falls back to the two-sample blend.
#version 460
layout (binding = 0) uniform sampler2D img;
layout (std140, binding = 0) uniform Rects {
    vec4 dst;
    vec4 src;
    vec4 opt;
};
layout (location = 0) in vec2 v_uv;
layout (location = 1) in vec2 v_c;
layout (location = 0) out vec4 o;
float luma(vec3 c) { return dot(c, vec3(0.299, 0.587, 0.114)); }
void main() {
    vec2 px = 1.0 / vec2(textureSize(img, 0));
    vec2 uv = v_uv;
    vec3 m = texture(img, uv).rgb;
    float lNW = luma(texture(img, uv + vec2(-1.0, -1.0) * px).rgb);
    float lNE = luma(texture(img, uv + vec2(1.0, -1.0) * px).rgb);
    float lSW = luma(texture(img, uv + vec2(-1.0, 1.0) * px).rgb);
    float lSE = luma(texture(img, uv + vec2(1.0, 1.0) * px).rgb);
    float lM = luma(m);
    float lMin = min(lM, min(min(lNW, lNE), min(lSW, lSE)));
    float lMax = max(lM, max(max(lNW, lNE), max(lSW, lSE)));
    if (lMax - lMin < max(0.0312, lMax * 0.125)) { o = vec4(m, 1.0); return; }   // no edge here
    vec2 dir = vec2(-((lNW + lNE) - (lSW + lSE)), (lNW + lSW) - (lNE + lSE));
    float reduce = max((lNW + lNE + lSW + lSE) * (0.25 / 8.0), 1.0 / 128.0);
    float rcp = 1.0 / (min(abs(dir.x), abs(dir.y)) + reduce);
    dir = clamp(dir * rcp, vec2(-8.0), vec2(8.0)) * px;
    vec3 a = 0.5 * (texture(img, uv + dir * (1.0 / 3.0 - 0.5)).rgb + texture(img, uv + dir * (2.0 / 3.0 - 0.5)).rgb);
    vec3 b = a * 0.5 + 0.25 * (texture(img, uv - dir * 0.5).rgb + texture(img, uv + dir * 0.5).rgb);
    float lB = luma(b);
    o = vec4((lB < lMin || lB > lMax) ? a : b, 1.0);
}
