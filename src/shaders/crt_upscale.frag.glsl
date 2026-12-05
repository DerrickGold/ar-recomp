#version 450

layout(location = 0) in vec4 v_color;
layout(location = 1) in vec2 v_uv;
layout(location = 0) out vec4 o_color;
layout(set = 2, binding = 0) uniform sampler2D u_texture;
layout(set = 3, binding = 0) uniform Context {
    vec4 mask; /* Mask gain in the gamma-encoded output space. */
};

void main() {
    /* Each output pixel belongs to one phosphor stripe. This pass also
     * performs the existing linear upscale from the CRT resolve texture. */
    float stripe = floor(mod(gl_FragCoord.x, 3.0));
    vec3 phosphor = mix(vec3(mask.x), vec3(1.0), equal(vec3(stripe), vec3(0, 1, 2)));
    o_color = texture(u_texture, v_uv) * vec4(phosphor, 1.0) * v_color;
}
