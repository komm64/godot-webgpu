#define INC_BIAS 0.125

struct IncPair {
	float a;
	float b;
};

float inc_combine(IncPair p) {
	return p.a * 0.5 + p.b * 0.25 + INC_BIAS;
}
