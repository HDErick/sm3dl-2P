#version 460
// The PICA's triangle setup for fragment lighting: before a triangle's quaternions (the surface's
// normal and tangent, one per corner) are interpolated, the second and third corners' are negated
// when they point away from the first's (dot < 0). q and -q are the same rotation, so a model may
// store either; interpolated across a triangle without the flip they pass near zero, and the
// normalized result turns that triangle's lighting dark (SM3DL's background bushes in World 1-1:
// dark triangles, worst in the binoculars; user 12-07). Citra does the same. Bound only for draws
// with fragment lighting on (dk_pica.c); everything else passes through unchanged.
layout (triangles) in;
layout (triangle_strip, max_vertices = 3) out;

layout (location = 0) in vec4 g_color[];
layout (location = 1) in vec4 g_uv01[];
layout (location = 2) in vec4 g_uv2w[];
layout (location = 3) in vec4 g_quat[];
layout (location = 4) in vec4 g_view[];

layout (location = 0) out vec4 v_color;
layout (location = 1) out vec4 v_uv01;
layout (location = 2) out vec4 v_uv2w;
layout (location = 3) out vec4 v_quat;
layout (location = 4) out vec4 v_view;

void main() {
    for (int i = 0; i < 3; i++) {
        gl_Position = gl_in[i].gl_Position;
        v_color = g_color[i];
        v_uv01 = g_uv01[i];
        v_uv2w = g_uv2w[i];
        v_quat = (i > 0 && dot(g_quat[0], g_quat[i]) < 0.0) ? -g_quat[i] : g_quat[i];
        v_view = g_view[i];
        EmitVertex();
    }
    EndPrimitive();
}
