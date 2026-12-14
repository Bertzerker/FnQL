#version 450

layout(set = 0, binding = 0) uniform sampler2D opaqueDepth;
layout(location = 0) out vec4 outColor;
layout(push_constant) uniform AOParams {
	vec4 projection; // inverse focal lengths, P[14], P[10]
	vec4 settings;   // world radius, strength, valid scene width and height
} pc;

// Positive view distance. Reject clear depth and DEPTH_RANGE_WEAPON,
// both for reverse Z and the forward Z build.
float distanceAt(ivec2 p) {
	float d = texelFetch(opaqueDepth, p, 0).r;
	bool valid = pc.projection.z > 0.0 ? (d > 0.0 && d < 0.6) : (d > 0.3 && d < 1.0);
	return valid ? pc.projection.z / (d + pc.projection.w) : 0.0;
}

layout(set = 1, binding = 0) uniform sampler2D halfAO;

void main() {
	ivec2 p = ivec2(gl_FragCoord.xy);
	outColor = vec4(0.0);
	ivec2 fullExtent = ivec2(pc.settings.zw);
	if (any(greaterThanEqual(p, fullExtent))) return;
	float center = distanceAt(p);
	if (center <= 0.0) return;

	// Each half-res sample stores occlusion for exactly pixel (2*x, 2*y).
	// Include four taps even at aligned centers to suppress grid artifacts.
	ivec2 halfExtent = min(textureSize(halfAO, 0), (fullExtent + 1) / 2);
	vec2 uv = vec2(p) * 0.5 - 0.25;
	ivec2 base = ivec2(floor(uv));
	vec2 f = fract(uv);
	float threshold = max(0.25, center * 0.012);
	float ao = 0.0, total = 0.0;
	for (int i = 0; i < 4; ++i) {
		ivec2 offset = ivec2(i & 1, i >> 1);
		ivec2 q = clamp(base + offset, ivec2(0), halfExtent - 1);
		if (any(greaterThanEqual(q * 2, fullExtent))) continue;
		float z = distanceAt(q * 2);
		vec2 bilinear = mix(vec2(1.0) - f, f, vec2(offset));
		float edge = 1.0 - smoothstep(0.25, 1.0, abs(center - z) / threshold);
		float weight = z > 0.0 ? bilinear.x * bilinear.y * edge : 0.0;
		ao += weight * texelFetch(halfAO, q, 0).r;
		total += weight;
	}
	outColor.a = pc.settings.y * ao / max(total, 1e-4);
}
