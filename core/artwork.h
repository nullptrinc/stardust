/* SPDX-License-Identifier: MIT */
#pragma once

namespace stardust {

// Both programs use rect_vertex. Coordinates and edge coverage are in device pixels.
inline constexpr char artwork_header[] = R"(
#ifdef GL_FRAGMENT_PRECISION_HIGH
precision highp float;
#else
precision mediump float;
#endif
varying mediump vec2 v_local;
uniform vec2 u_half;
uniform float u_radius;
uniform float u_alpha;
float coverage() {
	vec2 q = abs(v_local) - u_half + u_radius;
	float d = length(max(q, 0.0)) + min(max(q.x, q.y), 0.0) - u_radius;
	return u_alpha * clamp(0.5 - d, 0.0, 1.0);
}
)";

inline constexpr char image_fragment[] = R"(
uniform sampler2D u_image;
uniform vec2 u_uv_scale;
void main() {
	vec2 uv = 0.5 + 0.5 * (v_local / u_half) * u_uv_scale;
	gl_FragColor = texture2D(u_image, uv) * coverage();
}
)";

// Artwork is anchored to the right edge in a 94-unit-high design space.
inline constexpr char lunar_fragment[] = R"(
float dotAt(vec2 delta, float r, float aa) {
	return 1.0 - smoothstep(r - aa, r + aa, length(delta));
}
void main() {
	float unit = 47.0 / u_half.y;
	float aa = 0.6 * unit;
	vec2 p = (v_local - vec2(u_half.x, -u_half.y)) * unit;
	float t = clamp(0.5 + 0.46 * v_local.x / u_half.x + 0.05 * v_local.y / u_half.y, 0.0, 1.0);
	vec3 sky = mix(vec3(25.,30.,53.), vec3(48.,54.,90.), t);
	sky = mix(sky, vec3(103.,101.,150.), 1.0 - smoothstep(0., 1., length((p + vec2(47.,-113.)) / vec2(165.,84.))));
	vec2 m = p + vec2(72.,-66.);
	sky += vec3(42.,29.,16.) * (1.0 - smoothstep(44.,80.,length(m + 5.)));
	float stars = dotAt(p + vec2(126.,-22.),1.,aa) + dotAt(p + vec2(105.,-12.),0.8,aa)
		+ dotAt(p + vec2(150.,-45.),0.8,aa) + dotAt(p + vec2(18.,-24.),1.,aa)
		+ dotAt(p + vec2(134.,-68.),1.8,aa) + dotAt(p + vec2(87.,-7.),0.7,aa)
		+ dotAt(p + vec2(170.,-16.),0.7,aa);
	sky = mix(sky, vec3(255.,231.,194.), stars);
	float d = length(m - vec2(27.54,34.68)) / 116.24;
	vec3 moon = mix(vec3(38.,41.,64.),vec3(98.,85.,115.),clamp((d-.27)/.23,0.,1.));
	moon = mix(moon,vec3(224.,169.,119.),clamp((d-.50)/.18,0.,1.));
	moon = mix(moon,vec3(255.,223.,162.),clamp((d-.68)/.11,0.,1.));
	moon = mix(moon,vec3(255.,245.,220.),clamp((d-.79)/.06,0.,1.));
	moon = mix(moon,vec3(163.,114.,86.),0.14 * (dotAt(m+vec2(20.,27.),7.,aa)
		+ dotAt(m+vec2(35.,6.),5.,aa) + dotAt(m+vec2(4.,36.),3.,aa)));
	vec2 orbit = mat2(.927,.375,-.375,.927) * (p + vec2(73.,-61.));
	vec2 e = orbit / vec2(84.,19.);
	float dist = abs(length(e)-1.0) / max(length(e / vec2(84.,19.)),0.001);
	float ring = 0.6 * (1.0 - smoothstep(0.5-aa,0.5+aa,dist));
	vec3 gold = vec3(255.,244.,214.);
	if (orbit.y < 0.) sky = mix(sky,gold,ring * 0.35);
	vec3 color = mix(sky,moon,dotAt(m,51.,aa));
	if (orbit.y >= 0.) color = mix(color,gold,ring);
	gl_FragColor = vec4(color / 255.,1.) * coverage();
}
)";

} // namespace stardust
