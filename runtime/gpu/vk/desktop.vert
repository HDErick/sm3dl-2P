#version 450

layout(location = 0) in vec4 position;
layout(location = 1) in vec4 quaternion;
layout(location = 2) in vec4 color;
layout(location = 3) in vec4 uv01;
layout(location = 4) in vec3 uv2w;
layout(location = 5) in vec3 view;

layout(location = 0) out vec4 v_color;
layout(location = 1) out vec4 v_uv01;
layout(location = 2) out vec4 v_uv2w;
layout(location = 3) out vec4 v_quat;
layout(location = 4) out vec4 v_view;

void main() {
    gl_Position = vec4(position.xy, -position.z, position.w);
    v_quat = quaternion;
    v_color = color;
    v_uv01 = uv01;
    v_uv2w = vec4(uv2w, 0.0);
    v_view = vec4(view, 0.0);
}
