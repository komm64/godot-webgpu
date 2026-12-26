shader_type spatial;
render_mode unshaded, cull_disabled;

uniform bool full = true;
uniform bool tangent = true;
uniform bool skin = false;
varying float ok;

bool near(vec4 a, vec4 b) {
	return all(lessThan(abs(a - b), vec4(0.02)));
}

void vertex() {
	// One band per attribute, from the bottom up. See main.gd for the values.
	int band = int(floor(VERTEX.y * 12.0));
	float t = float(band + 1) / 16.0;
	bool good = true;
	if (band == 0) {
		good = !full || near(vec4(NORMAL, 0.0), vec4(normalize(vec3(t, 0.0, 1.0)), 0.0));
	} else if (band == 1) {
		good = !full || !tangent || near(vec4(TANGENT, 0.0), vec4(normalize(vec3(1.0, 0.0, -t)), 0.0));
	} else if (band == 2) {
		good = near(COLOR, full ? vec4(t, 1.0 - t, 0.5, 1.0) : vec4(1.0));
	} else if (band == 3) {
		good = near(vec4(UV, 0.0, 0.0), full ? vec4(t, 2.0 * t, 0.0, 0.0) : vec4(0.0));
	} else if (band == 4) {
		good = near(vec4(UV2, 0.0, 0.0), full ? vec4(3.0 * t, t, 0.0, 0.0) : vec4(0.0));
	} else if (band == 5) {
		good = near(CUSTOM0, full ? vec4(t, 2.0 * t, 3.0 * t, 4.0 * t) : vec4(0.0));
	} else if (band == 6) {
		good = near(CUSTOM1, full ? vec4(1.0 - t, t, 0.25, 0.75) : vec4(0.0));
	} else if (band == 7) {
		good = near(vec4(CUSTOM2.xy, 0.0, 0.0), full ? vec4(5.0 * t, t, 0.0, 0.0) : vec4(0.0));
	} else if (band == 8) {
		good = near(vec4(CUSTOM3.x, 0.0, 0.0, 0.0), full ? vec4(6.0 * t, 0.0, 0.0, 0.0) : vec4(0.0));
	} else if (band == 9) {
		good = BONE_INDICES == (skin ? uvec4(0u, 1u, 0u, 1u) : uvec4(0u));
	} else if (band == 10) {
		good = near(BONE_WEIGHTS, skin ? vec4(0.25, 0.75, 0.0, 0.0) : vec4(0.0));
	}
	ok = good ? 1.0 : 0.0;
	// POINT_SIZE
}

void fragment() {
	ALBEDO = vec3(1.0 - ok, ok, 0.0);
}
