// SM3DL-nx: a piece of the bottom screen over the top screen. Modes (opt.x): 0 the dark background
// see-through, brighter parts more opaque (MSR-nx's readouts); 1 as it is; 2 cut to the circle that
// fills the rectangle, soft edge (the item box); 3 the pointer, a white ring with a dark rim (no texture); 4 black (dims what is under it);
// 5 the texture with its own alpha (the port menu's window and the frame counter).
#version 460
layout (binding = 0) uniform sampler2D bottom;
layout (std140, binding = 0) uniform Rects {
    vec4 dst;
    vec4 src;
    vec4 opt;
};
layout (location = 0) in vec2 v_uv;
layout (location = 1) in vec2 v_c;
layout (location = 0) out vec4 o;
void main() {
    int mode = int(opt.x + 0.5);
    float d = length(v_c - vec2(0.5)) * 2.0;   // 0 at the centre, 1 at the edge's middle
    if (mode == 3) {
        float ring = smoothstep(0.55, 0.62, d) * (1.0 - smoothstep(0.80, 0.87, d));
        float rim = smoothstep(0.80, 0.86, d) * (1.0 - smoothstep(0.93, 1.0, d));
        float dot_ = 1.0 - smoothstep(0.12, 0.2, d);
        o = vec4(vec3(ring + dot_), max(ring + dot_, rim * 0.8) * opt.y);
        return;
    }
    if (mode == 4) { o = vec4(0.0, 0.0, 0.0, opt.y); return; }
    if (mode == 5) { o = texture(bottom, v_uv); o.a *= opt.y; return; }
    vec3 c = texture(bottom, v_uv).rgb;
    float a = 1.0;
    if (mode == 0) {
        float m = max(c.r, max(c.g, c.b));
        a = 0.3 + 0.7 * clamp((m - 0.25) / 0.45, 0.0, 1.0);
    } else if (mode == 2) a = 1.0 - smoothstep(0.94, 1.0, d);
    o = vec4(c, a * opt.y);
}
