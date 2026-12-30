#version 450

// Heavy pixels for contention_bench: cost grows with the iterations.
layout(push_constant) uniform Push {
    layout(offset = 48) int iterations;
} push;
layout(location = 0) in vec2 uv;
layout(location = 0) out vec4 color;

void main() {
    vec4 v = vec4(uv, uv.yx + 0.37);
    for (int i = 0; i < push.iterations; ++i) v = fract(v * 1.7013 + v.wxyz * 0.3171 + 0.113);
    color = v;
}