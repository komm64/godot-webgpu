#[vertex]
#version 450

layout(push_constant, std430) uniform Params {
	vec4 rect; // x0, y0, x1, y1 in NDC
	float depth;
	float pad0;
	float pad1;
	float pad2;
} pc;

void main() {
	vec2 verts[6] = vec2[](
		vec2(pc.rect.x, pc.rect.y),
		vec2(pc.rect.z, pc.rect.y),
		vec2(pc.rect.z, pc.rect.w),
		vec2(pc.rect.x, pc.rect.y),
		vec2(pc.rect.z, pc.rect.w),
		vec2(pc.rect.x, pc.rect.w)
	);
	gl_Position = vec4(verts[gl_VertexIndex], pc.depth, 1.0);
}

#[fragment]
#version 450

void main() {
}
