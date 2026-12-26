#[vertex]
#version 450

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.0, 1.0);
}

#[fragment]
#version 450
#extension GL_EXT_shader_image_int64 : require

layout(set = 0, binding = 0, r64ui) uniform writeonly u64image2D unused_img;

layout(location = 0) out vec4 frag_color;

void main() {
	frag_color = vec4(64.0 / 255.0, 128.0 / 255.0, 192.0 / 255.0, 1.0);
}
