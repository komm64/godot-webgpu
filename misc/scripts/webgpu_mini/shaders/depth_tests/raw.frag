// SPDX-License-Identifier: MIT
#version 450
layout(set=1,binding=4) uniform texture2D atlas;
layout(set=1,binding=14) uniform sampler smp;
layout(set=0,binding=2) uniform samplerShadow cmp;
layout(location=0) out vec4 pixel;
const vec2 probes[10] = vec2[](
    vec2(0.0,0.0), vec2(1.0,1.0), vec2(-0.6,1.7), vec2(0.5,0.5),
    vec2(0.25,0.75), vec2(0.99,0.01), vec2(0.625,0.375), vec2(0.125,0.875),
    vec2(1.02,0.5), vec2(0.5,-0.03));
void main() {
    vec2 uv = probes[int(gl_FragCoord.x)];
    float raw = textureLod(sampler2D(atlas,smp),uv,0.0).x;
    float comparison = texture(sampler2DShadow(atlas,cmp),vec3(uv,0.2));
    pixel = vec4(raw,comparison,0.0,1.0);
}
