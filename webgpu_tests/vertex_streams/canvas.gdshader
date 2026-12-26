shader_type canvas_item;

varying float ok;

bool near(vec4 a, vec4 b) {
	return all(lessThan(abs(a - b), vec4(0.02)));
}

void vertex() {
	int band = int(floor(VERTEX.y * 12.0));
	float t = float(band + 1) / 16.0;
	bool good = true;
	if (band == 2) {
		good = near(COLOR, vec4(t, 1.0 - t, 0.5, 1.0));
	} else if (band == 3) {
		good = near(vec4(UV, 0.0, 0.0), vec4(t, 2.0 * t, 0.0, 0.0));
	} else if (band == 5) {
		good = near(CUSTOM0, vec4(t, 2.0 * t, 3.0 * t, 4.0 * t));
	} else if (band == 6) {
		good = near(CUSTOM1, vec4(1.0 - t, t, 0.25, 0.75));
	}
	ok = good ? 1.0 : 0.0;
}

void fragment() {
	COLOR = vec4(1.0 - ok, ok, 0.0, 1.0);
}
