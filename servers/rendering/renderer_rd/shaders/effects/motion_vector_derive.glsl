#[compute]

#version 450

#VERSION_DEFINES

#include "motion_vector_inc.glsl"

layout(local_size_x = 8, local_size_y = 8, local_size_z = 1) in;

layout(rg16f, set = 0, binding = 0) uniform restrict image2D velocity_buffer;
layout(set = 0, binding = 1) uniform sampler2D depth_buffer;

layout(push_constant, std430) uniform Params {
	highp mat4 reprojection_matrix;
	ivec2 resolution;
	vec2 inv_resolution;
}
params;

void main() {
	ivec2 pos = ivec2(gl_GlobalInvocationID.xy);
	if (pos.x >= params.resolution.x || pos.y >= params.resolution.y) {
		return;
	}

	vec2 vel = imageLoad(velocity_buffer, pos).xy;
	if (all(lessThanEqual(vel, vec2(-1.0, -1.0)))) {
		float depth = texelFetch(depth_buffer, pos, 0).x;
		vec2 uv = (vec2(pos) + 0.5) * params.inv_resolution;
		vec2 derived = derive_motion_vector(uv, depth, params.reprojection_matrix);
		imageStore(velocity_buffer, pos, vec4(derived, 0.0, 0.0));
	}
}
