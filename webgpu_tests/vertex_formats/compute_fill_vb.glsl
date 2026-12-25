#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) writeonly buffer VertBuf {
	vec4 data[];
} vb;

layout(push_constant, std430) uniform Params {
	int phase;
	int count;
	int pad0;
	int pad1;
} pc;

void main() {
	int i = int(gl_GlobalInvocationID.x);
	if (i >= pc.count) {
		return;
	}
	float fi = float(i);
	float fp = float(pc.phase);
	vb.data[i * 2 + 0] = vec4(fi * 1.5 + 0.25 + fp * 10.0, -fi * 2.25 - fp * 4.0, fi * fi + 0.5, 100.0 + fi + fp * 32.0);
	vb.data[i * 2 + 1] = vec4(float(i + 1) * 0.125 + fp, float(7 - i) * 3.5, -0.75 - fi - fp * 2.0, fi * 16.0 + fp * 0.5);
}
