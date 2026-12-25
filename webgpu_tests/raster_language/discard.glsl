#[vertex]
#version 450

void main() {
	const vec2 verts[3] = vec2[](
		vec2(-1.0, -1.0),
		vec2(3.0, -1.0),
		vec2(-1.0, 3.0)
	);
	gl_Position = vec4(verts[gl_VertexIndex], 0.25, 1.0);
}

#[fragment]
#version 450

layout(set = 0, binding = 0, std430) buffer SideEffects {
	uint vals[16];
} side_effects;

layout(location = 0) out vec4 frag_color;

void main() {
	int px = int(gl_FragCoord.x);
	int py = int(gl_FragCoord.y);
	int idx = py * 4 + px;

	// Side effect before any discard must be visible for all 16 covered fragments.
	side_effects.vals[idx] = uint(idx + 100);

	// Discard in a branch.
	if (px == 0) {
		discard;
	}

	// Discard after a dynamic loop whose trip count depends on px.
	int acc = 0;
	for (int i = 0; i < px + 2; i++) {
		acc += i + 1;
	}
	if (acc == 6) {
		discard;
	}

	frag_color = vec4(200.0 / 255.0, 100.0 / 255.0, 50.0 / 255.0, 1.0);
}
