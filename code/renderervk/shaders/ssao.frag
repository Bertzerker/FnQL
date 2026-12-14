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

// Four opposing pairs avoid a directional bias without temporal noise.
const vec2 disk[8] = vec2[8](
	vec2(0.16, 0.0), vec2(-0.16, 0.0), vec2(0.0, 0.23), vec2(0.0, -0.23),
	vec2(0.34, 0.34), vec2(-0.34, -0.34), vec2(0.53, -0.53), vec2(-0.53, 0.53)
);

vec3 positionAt(ivec2 p, ivec2 extent) {
	if (any(lessThan(p, ivec2(0))) || any(greaterThanEqual(p, extent))) {
		return vec3(0.0);
	}
	vec2 xy = ((vec2(p) + 0.5) * 2.0 / vec2(extent) - 1.0) * pc.projection.xy;
	return vec3(xy, 1.0) * distanceAt(p);
}

// Prefer the neighbor on the same surface when estimating the normal.
vec3 tangentAt(vec3 center, vec3 lo, vec3 hi) {
	if (lo.z <= 0.0 && hi.z <= 0.0) return vec3(0.0);
	if (lo.z <= 0.0 || (hi.z > 0.0 && abs(hi.z-center.z) < abs(lo.z-center.z))) {
		return hi - center;
	}
	return center - lo;
}

void main() {
	ivec2 extent = ivec2(pc.settings.zw);
	ivec2 p = ivec2(gl_FragCoord.xy) * 2;
	vec3 center = positionAt(p, extent);
	outColor = vec4(0.0);
	if (center.z <= 0.0) return;
	float radius = pc.settings.x;
	vec2 pixels = min(vec2(72.0), 0.5 * vec2(extent) * radius / (center.z * pc.projection.xy));
	if (max(pixels.x, pixels.y) < 1.0) return;

	vec3 dx = tangentAt(center, positionAt(p-ivec2(1,0), extent), positionAt(p+ivec2(1,0), extent));
	vec3 dy = tangentAt(center, positionAt(p-ivec2(0,1), extent), positionAt(p+ivec2(0,1), extent));
	vec3 normal = cross(dy, dx);
	if (dot(normal, normal) < 1e-16) return;
	normal = normalize(normal);

	float ao = 0.0;
	for (int i = 0; i < 8; ++i) {
		vec3 samplePos = positionAt(p + ivec2(round(disk[i] * pixels)), extent);
		vec3 v = samplePos - center;
		float d2 = max(dot(v, v), 1e-8);
		float cosine = max(0.0, dot(normal, v) * inversesqrt(d2) - 0.08);
		float weight = max(0.0, 1.0 - d2 / (radius * radius));
		if (samplePos.z > 0.0) ao += cosine * weight;
	}
	outColor.r = min(1.0, ao * 0.35);
}
