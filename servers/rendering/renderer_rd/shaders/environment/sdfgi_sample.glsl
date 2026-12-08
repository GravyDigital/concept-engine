#[compute]

#version 450

#VERSION_DEFINES

// Concept Engine: RenderingServer.viewport_sdfgi_sample. The diffuse light SDFGI gives a point, read from the
// same probes, with the same occlusion and weights as gi.glsl's sdfvoxel_gi_process (keep the two in step), at
// points a caller supplies instead of a screen's pixels. A bake tool records it into a lightmap so the live GI's
// look can be drawn without SDFGI running. Per point it returns a linear fit of the irradiance over directions,
// E(d) = c0 + c . d, from five reads (mode 0: the normal and four tilted 60 degrees from it, for a surface) or six
// (mode 1: the six axes, for a probe in free space).

layout(local_size_x = 64, local_size_y = 1, local_size_z = 1) in;

#define SDFGI_MAX_CASCADES 8

layout(set = 0, binding = 1) uniform texture2DArray lightprobe_texture;
layout(set = 0, binding = 2) uniform texture3D occlusion_texture;
layout(set = 0, binding = 3) uniform sampler linear_sampler;

struct ProbeCascadeData {
	vec3 position;
	float to_probe;
	ivec3 probe_world_offset;
	float to_cell; // 1/bounds * grid_size
	vec3 pad;
	float exposure_normalization;
};

layout(set = 0, binding = 4, std140) uniform SDFGI {
	vec3 grid_size;
	uint max_cascades;

	bool use_occlusion;
	int probe_axis_size;
	float probe_to_uvw;
	float normal_bias;

	vec3 lightprobe_tex_pixel_size;
	float energy;

	vec3 lightprobe_uv_offset;
	float y_mult;

	vec3 occlusion_clamp;
	uint pad3;

	vec3 occlusion_renormalize;
	uint pad4;

	vec3 cascade_probe_size;
	uint pad5;

	ProbeCascadeData cascades[SDFGI_MAX_CASCADES];
}
sdfgi;

// Per point: position (xyz, world), normal (xyz, world).
layout(set = 0, binding = 5, std430) restrict readonly buffer Points {
	vec4 data[];
}
points;

// Per point: (c0.rgb, found), (cx.rgb, 0), (cy.rgb, 0), (cz.rgb, 0).
layout(set = 0, binding = 6, std430) restrict writeonly buffer Result {
	vec4 data[];
}
result;

layout(push_constant, std430) uniform Params {
	vec3 origin; // the camera position the SDFGI data was laid out for (the UBO's cascade positions are relative to it)
	uint count;
	uint mode;
	int min_cascade; // < 0: as the live renderer picks and blends (by distance from origin); else the first cascade >= it that holds the point, unblended
	uint pad0;
	uint pad1;
}
params;

vec2 octahedron_wrap(vec2 v) {
	vec2 signVal;
	signVal.x = v.x >= 0.0 ? 1.0 : -1.0;
	signVal.y = v.y >= 0.0 ? 1.0 : -1.0;
	return (1.0 - abs(v.yx)) * signVal;
}

vec2 octahedron_encode(vec3 n) {
	n /= (abs(n.x) + abs(n.y) + abs(n.z));
	n.xy = n.z >= 0.0 ? n.xy : octahedron_wrap(n.xy);
	n.xy = n.xy * 0.5 + 0.5;
	return n.xy;
}

// gi.glsl's sdfvoxel_gi_process, diffuse only.
vec3 cascade_diffuse(uint cascade, vec3 cascade_pos, vec3 cam_normal) {
	cascade_pos += cam_normal * sdfgi.normal_bias;

	vec3 base_pos = floor(cascade_pos);
	ivec3 probe_base_pos = ivec3(base_pos);

	vec4 diffuse_accum = vec4(0.0);

	ivec3 tex_pos = ivec3(probe_base_pos.xy, int(cascade));
	tex_pos.x += probe_base_pos.z * sdfgi.probe_axis_size;
	tex_pos.xy = tex_pos.xy * (OCT_SIZE + 2) + ivec2(1);

	vec3 diffuse_posf = (vec3(tex_pos) + vec3(octahedron_encode(cam_normal) * float(OCT_SIZE), 0.0)) * sdfgi.lightprobe_tex_pixel_size;

	for (uint j = 0; j < 8; j++) {
		ivec3 offset = (ivec3(j) >> ivec3(0, 1, 2)) & ivec3(1, 1, 1);
		ivec3 probe_posi = probe_base_pos;
		probe_posi += offset;

		vec3 probe_pos = vec3(probe_posi);
		vec3 probe_to_pos = cascade_pos - probe_pos;
		vec3 probe_dir = normalize(-probe_to_pos);

		vec3 trilinear = vec3(1.0) - abs(probe_to_pos);
		float weight = trilinear.x * trilinear.y * trilinear.z * max(0.005, dot(cam_normal, probe_dir));

		if (sdfgi.use_occlusion) {
			ivec3 occ_indexv = abs((sdfgi.cascades[cascade].probe_world_offset + probe_posi) & ivec3(1, 1, 1)) * ivec3(1, 2, 4);
			vec4 occ_mask = mix(vec4(0.0), vec4(1.0), equal(ivec4(occ_indexv.x | occ_indexv.y), ivec4(0, 1, 2, 3)));

			vec3 occ_pos = clamp(cascade_pos, probe_pos - sdfgi.occlusion_clamp, probe_pos + sdfgi.occlusion_clamp) * sdfgi.probe_to_uvw;
			occ_pos.z += float(cascade);
			if (occ_indexv.z != 0) {
				occ_pos.x += 1.0;
			}

			occ_pos *= sdfgi.occlusion_renormalize;
			float occlusion = dot(textureLod(sampler3D(occlusion_texture, linear_sampler), occ_pos, 0.0), occ_mask);

			weight *= max(occlusion, 0.01);
		}

		vec3 pos_uvw = diffuse_posf;
		pos_uvw.xy += vec2(offset.xy) * sdfgi.lightprobe_uv_offset.xy;
		pos_uvw.x += float(offset.z) * sdfgi.lightprobe_uv_offset.z;
		vec3 diffuse = textureLod(sampler2DArray(lightprobe_texture, linear_sampler), pos_uvw, 0.0).rgb;

		diffuse_accum += vec4(diffuse * weight * sdfgi.cascades[cascade].exposure_normalization, weight);
	}

	if (diffuse_accum.a > 0.0) {
		diffuse_accum.rgb /= diffuse_accum.a;
	}
	return diffuse_accum.rgb;
}

// gi.glsl's sdfgi_process, diffuse only: rgb, and a = SDFGI's share (gi.glsl's ambient_light.a): 0 when no
// cascade holds the point, 1 - blend where the last cascade fades out (the environment's ambient fills the rest).
vec4 sdfgi_diffuse(vec3 vertex, vec3 normal) {
	vertex.y *= sdfgi.y_mult;
	normal.y *= sdfgi.y_mult;
	normal = normalize(normal);

	uint first = params.min_cascade < 0 ? 0u : uint(params.min_cascade);
	uint cascade = 0xFFFFFFFF;
	vec3 cascade_pos;
	for (uint i = first; i < sdfgi.max_cascades; i++) {
		cascade_pos = (vertex - sdfgi.cascades[i].position) * sdfgi.cascades[i].to_probe;
		if (any(lessThan(cascade_pos, vec3(0.0))) || any(greaterThanEqual(cascade_pos, sdfgi.cascade_probe_size))) {
			continue;
		}
		cascade = i;
		break;
	}
	if (cascade >= SDFGI_MAX_CASCADES) {
		return vec4(0.0);
	}

	vec3 diffuse = cascade_diffuse(cascade, cascade_pos, normal);
	float share = 1.0;

	if (params.min_cascade < 0) {
		float blend_from = (float(sdfgi.probe_axis_size - 1) / 2.0) - 2.5;
		float blend_to = blend_from + 2.0;
		vec3 inner_pos = vertex * sdfgi.cascades[cascade].to_probe;
		float len = length(inner_pos);
		inner_pos = abs(normalize(inner_pos));
		len *= max(inner_pos.x, max(inner_pos.y, inner_pos.z));
		float blend = len >= blend_from ? smoothstep(blend_from, blend_to, len) : 0.0;
		if (blend > 0.0) {
			if (cascade == sdfgi.max_cascades - 1) {
				// As gi.glsl: the last cascade fades out, and the environment's ambient light makes up the rest.
				share = 1.0 - blend;
			} else {
				vec3 cascade_pos2 = (vertex - sdfgi.cascades[cascade + 1].position) * sdfgi.cascades[cascade + 1].to_probe;
				diffuse = mix(diffuse, cascade_diffuse(cascade + 1, cascade_pos2, normal), blend);
			}
		}
	}

	return vec4(diffuse * sdfgi.energy, share);
}

void main() {
	uint index = gl_GlobalInvocationID.x;
	if (index >= params.count) {
		return;
	}
	vec3 vertex = points.data[index * 2].xyz - params.origin;
	vec3 n = normalize(points.data[index * 2 + 1].xyz);

	vec3 c0;
	vec3 cx;
	vec3 cy;
	vec3 cz;
	float found;

	if (params.mode == 1) {
		vec4 px = sdfgi_diffuse(vertex, vec3(1, 0, 0));
		vec4 nx = sdfgi_diffuse(vertex, vec3(-1, 0, 0));
		vec4 py = sdfgi_diffuse(vertex, vec3(0, 1, 0));
		vec4 ny = sdfgi_diffuse(vertex, vec3(0, -1, 0));
		vec4 pz = sdfgi_diffuse(vertex, vec3(0, 0, 1));
		vec4 nz = sdfgi_diffuse(vertex, vec3(0, 0, -1));
		c0 = (px.rgb + nx.rgb + py.rgb + ny.rgb + pz.rgb + nz.rgb) / 6.0;
		cx = (px.rgb - nx.rgb) * 0.5;
		cy = (py.rgb - ny.rgb) * 0.5;
		cz = (pz.rgb - nz.rgb) * 0.5;
		found = min(min(px.a, nx.a), min(min(py.a, ny.a), min(pz.a, nz.a)));
	} else {
		// A tangent frame around the normal, and four directions tilted 60 degrees from it.
		vec3 v0 = abs(n.z) < 0.999 ? vec3(0.0, 0.0, 1.0) : vec3(0.0, 1.0, 0.0);
		vec3 t = normalize(cross(v0, n));
		vec3 b = cross(n, t);
		const float ct = 0.5;
		const float st = 0.8660254;
		vec4 en = sdfgi_diffuse(vertex, n);
		vec4 tp = sdfgi_diffuse(vertex, ct * n + st * t);
		vec4 tn = sdfgi_diffuse(vertex, ct * n - st * t);
		vec4 bp = sdfgi_diffuse(vertex, ct * n + st * b);
		vec4 bn = sdfgi_diffuse(vertex, ct * n - st * b);
		// E(n) = c0 + cn; the tilted mean = c0 + cos(60) cn; the opposite pairs give ct and cb.
		vec3 tilted = (tp.rgb + tn.rgb + bp.rgb + bn.rgb) * 0.25;
		vec3 cn = (en.rgb - tilted) / (1.0 - ct);
		vec3 c_t = (tp.rgb - tn.rgb) / (2.0 * st);
		vec3 c_b = (bp.rgb - bn.rgb) / (2.0 * st);
		c0 = en.rgb - cn;
		// Per channel, the gradient back in world axes.
		cx = cn * n.x + c_t * t.x + c_b * b.x;
		cy = cn * n.y + c_t * t.y + c_b * b.y;
		cz = cn * n.z + c_t * t.z + c_b * b.z;
		found = min(en.a, min(min(tp.a, tn.a), min(bp.a, bn.a)));
	}

	result.data[index * 4 + 0] = vec4(c0, found);
	result.data[index * 4 + 1] = vec4(cx, 0.0);
	result.data[index * 4 + 2] = vec4(cy, 0.0);
	result.data[index * 4 + 3] = vec4(cz, 0.0);
}
