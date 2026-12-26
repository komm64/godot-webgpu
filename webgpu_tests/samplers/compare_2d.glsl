#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0) uniform sampler2DShadow src_tex;
layout(set = 0, binding = 1, std430) readonly buffer ReqBuf {
	vec4 reqs[];
} req_buf;
layout(set = 0, binding = 2, std430) writeonly buffer OutBuf {
	float values[];
} out_buf;

layout(push_constant, std430) uniform Params {
	int count;
	int pad0;
	int pad1;
	int pad2;
} pc;

void main() {
	for (int i = 0; i < pc.count; i++) {
		vec4 r = req_buf.reqs[i];
		out_buf.values[i] = textureLod(src_tex, vec3(r.xy, r.z), 0.0);
	}
}
