#[compute]
#version 450

layout(local_size_x = 1, local_size_y = 1, local_size_z = 1) in;

layout(set = 0, binding = 0, std430) writeonly buffer VertBuf {
	vec4 data[];
} vert_buf;

void main() {
	vec4 col = vec4(80.0 / 255.0, 160.0 / 255.0, 240.0 / 255.0, 1.0);
	vert_buf.data[0] = vec4(-1.0, -1.0, 0.0, 1.0);
	vert_buf.data[1] = col;
	vert_buf.data[2] = vec4(3.0, -1.0, 0.0, 1.0);
	vert_buf.data[3] = col;
	vert_buf.data[4] = vec4(-1.0, 3.0, 0.0, 1.0);
	vert_buf.data[5] = col;
}
