#[vertex]
#version 450

layout(location = 0) flat out vec3 v_rgb;
layout(location = 1) out float v_ndc_y;

void main() {
	// Four 4x4 quadrants in Vulkan NDC: (-1,-1) top-left, (+1,+1) bottom-right.
	// Each quadrant is two CW triangles in framebuffer space (y down).
	const vec4 rects[4] = vec4[](
		vec4(-1.0, -1.0, 0.0, 0.0), // Top-left
		vec4(0.0, -1.0, 1.0, 0.0),  // Top-right
		vec4(-1.0, 0.0, 0.0, 1.0),  // Bottom-left
		vec4(0.0, 0.0, 1.0, 1.0)    // Bottom-right
	);
	const vec3 colors[4] = vec3[](
		vec3(220.0, 40.0, 20.0) / 255.0,
		vec3(40.0, 220.0, 20.0) / 255.0,
		vec3(20.0, 40.0, 220.0) / 255.0,
		vec3(220.0, 200.0, 40.0) / 255.0
	);

	int q = gl_VertexIndex / 6;
	int v = gl_VertexIndex % 6;
	vec4 r = rects[q];

	vec2 tl = vec2(r.x, r.y);
	vec2 tr = vec2(r.z, r.y);
	vec2 bl = vec2(r.x, r.w);
	vec2 br = vec2(r.z, r.w);

	vec2 pos;
	if (v == 0) {
		pos = tl;
	} else if (v == 1) {
		pos = tr;
	} else if (v == 2) {
		pos = bl;
	} else if (v == 3) {
		pos = tr;
	} else if (v == 4) {
		pos = br;
	} else {
		pos = bl;
	}

	gl_Position = vec4(pos, 0.5, 1.0);
	v_rgb = colors[q];
	v_ndc_y = pos.y;
}

#[fragment]
#version 450

layout(location = 0) flat in vec3 v_rgb;
layout(location = 1) in float v_ndc_y;

layout(location = 0) out vec4 frag_color;

void main() {
	// Verify front-facing, gl_FragCoord.y orientation, and dFdy sign in alpha bits.
	uint bits = 31u;
	if (gl_FrontFacing) {
		bits += 32u;
	}
	bool ndc_top = v_ndc_y < 0.0;
	bool frag_top = gl_FragCoord.y < 4.0;
	if (ndc_top == frag_top) {
		bits += 64u;
	}
	float dy_ndc = dFdy(v_ndc_y);
	float dy_frag = dFdy(gl_FragCoord.y);
	if (dy_ndc > 0.1 && dy_frag > 0.5) {
		bits += 128u;
	}
	frag_color = vec4(v_rgb, float(bits) / 255.0);
}
