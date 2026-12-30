#version 450

// A centred quad as a triangle strip, rotated to match the display's pre-transform.
layout(push_constant) uniform Push {
    vec4 rotation;  // column-major 2x2
    vec2 scale;     // share of the window, keeps the aspect ratio
    vec2 uvOffset;
    vec2 uvScale;
} push;

layout(location = 0) out vec2 uv;

void main() {
    vec2 corner = vec2(gl_VertexIndex & 1, gl_VertexIndex >> 1);
    uv = push.uvOffset + corner * push.uvScale;
    vec2 position = (corner * 2.0 - 1.0) * push.scale;
    gl_Position = vec4(mat2(push.rotation.xy, push.rotation.zw) * position, 0.0, 1.0);
}
