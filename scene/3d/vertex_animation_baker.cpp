/**************************************************************************/
/*  vertex_animation_baker.cpp                                            */
/**************************************************************************/
/*                         This file is part of:                          */
/*                             GODOT ENGINE                               */
/*                        https://godotengine.org                         */
/**************************************************************************/
/* Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md). */
/* Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.                  */
/*                                                                        */
/* Permission is hereby granted, free of charge, to any person obtaining  */
/* a copy of this software and associated documentation files (the        */
/* "Software"), to deal in the Software without restriction, including    */
/* without limitation the rights to use, copy, modify, merge, publish,    */
/* distribute, sublicense, and/or sell copies of the Software, and to     */
/* permit persons to whom the Software is furnished to do so, subject to  */
/* the following conditions:                                              */
/*                                                                        */
/* The above copyright notice and this permission notice shall be         */
/* included in all copies or substantial portions of the Software.        */
/*                                                                        */
/* THE SOFTWARE IS PROVIDED "AS IS", WITHOUT WARRANTY OF ANY KIND,        */
/* EXPRESS OR IMPLIED, INCLUDING BUT NOT LIMITED TO THE WARRANTIES OF     */
/* MERCHANTABILITY, FITNESS FOR A PARTICULAR PURPOSE AND NONINFRINGEMENT. */
/* IN NO EVENT SHALL THE AUTHORS OR COPYRIGHT HOLDERS BE LIABLE FOR ANY   */
/* CLAIM, DAMAGES OR OTHER LIABILITY, WHETHER IN AN ACTION OF CONTRACT,   */
/* TORT OR OTHERWISE, ARISING FROM, OUT OF OR IN CONNECTION WITH THE      */
/* SOFTWARE OR THE USE OR OTHER DEALINGS IN THE SOFTWARE.                 */
/**************************************************************************/

// Concept Engine: see vertex_animation_baker.h and doc/classes/VertexAnimationBaker.xml.

#include "vertex_animation_baker.h"

#include "core/io/image.h"
#include "core/math/math_funcs.h"
#include "core/object/class_db.h"
#include "core/object/worker_thread_pool.h"
#include "core/templates/local_vector.h"
#include "scene/3d/skeleton_3d.h"
#include "scene/resources/3d/skin.h"
#include "scene/resources/image_texture.h"
#include "scene/resources/material.h"
#include "scene/resources/mesh.h"
#include "scene/resources/shader.h"
#include "scene/resources/texture.h"

namespace {

// One mesh surface, as the GPU sees it: the vertex order of surface_get_arrays() is the vertex buffer order, which
// is what VERTEX_ID indexes in the shader.
struct VATSurface {
	Vector<Vector3> vertices;
	Vector<Vector3> normals;
	Vector<float> tangents;
	Vector<int> bones;
	Vector<float> weights;
	uint32_t bones_per_vertex = 0; // 0 means the surface has no skin data and is baked at its rest position.
	uint32_t offset = 0; // First texel column (global vertex index) of this surface within a frame.
	uint32_t count = 0;
};

struct VATBakeJob {
	const VATSurface *surfaces = nullptr;
	uint32_t surface_count = 0;
	const Transform3D *skin_transforms = nullptr; // frame_count * bind_count, each = bone global pose * bind pose.
	uint32_t bind_count = 0;
	uint64_t frame_texels = 0; // rows_per_frame * texture_width.
	bool half_positions = false;
	uint8_t *positions = nullptr;
	uint8_t *normals = nullptr; // Always RGBAH: unit vectors lose nothing visible in half precision.
	uint8_t *tangents = nullptr; // Always RGBAH.
	AABB *frame_aabbs = nullptr; // One per frame, merged after the (possibly threaded) bake.
};

_FORCE_INLINE_ void _vat_write_float(uint8_t *p_base, uint64_t p_texel, float p_x, float p_y, float p_z, float p_w) {
	float *dst = reinterpret_cast<float *>(p_base) + p_texel * 4;
	dst[0] = p_x;
	dst[1] = p_y;
	dst[2] = p_z;
	dst[3] = p_w;
}

_FORCE_INLINE_ void _vat_write_half(uint8_t *p_base, uint64_t p_texel, float p_x, float p_y, float p_z, float p_w) {
	uint16_t *dst = reinterpret_cast<uint16_t *>(p_base) + p_texel * 4;
	dst[0] = Math::make_half_float(p_x);
	dst[1] = Math::make_half_float(p_y);
	dst[2] = Math::make_half_float(p_z);
	dst[3] = Math::make_half_float(p_w);
}

_FORCE_INLINE_ Vector3 _vat_normalized_or(const Vector3 &p_vec, const Vector3 &p_fallback) {
	const real_t len = p_vec.length();
	return len > (real_t)CMP_EPSILON ? p_vec / len : p_fallback;
}

// Skins every vertex of every surface for one frame. Matches the GPU skinning in skeleton.glsl: the weighted bone
// matrices are summed first, then applied (weights are not renormalized), and normals/tangents use that matrix's
// basis and are normalized afterwards. Everything was validated before this runs, so there are no error paths here
// (they would be unsafe to print from worker threads anyway).
void _vat_bake_frame(void *p_userdata, uint32_t p_frame) {
	const VATBakeJob &job = *static_cast<const VATBakeJob *>(p_userdata);
	const Transform3D *xforms = job.skin_transforms + (uint64_t)p_frame * job.bind_count;
	const uint64_t frame_base = (uint64_t)p_frame * job.frame_texels;

	AABB aabb;
	bool aabb_started = false;

	for (uint32_t s = 0; s < job.surface_count; s++) {
		const VATSurface &surf = job.surfaces[s];
		const Vector3 *src_vertices = surf.vertices.ptr();
		const Vector3 *src_normals = surf.normals.size() == (int64_t)surf.count ? surf.normals.ptr() : nullptr;
		const float *src_tangents = surf.tangents.size() == (int64_t)surf.count * 4 ? surf.tangents.ptr() : nullptr;
		const int *src_bones = surf.bones.ptr();
		const float *src_weights = surf.weights.ptr();
		const uint32_t bpv = surf.bones_per_vertex;

		for (uint32_t i = 0; i < surf.count; i++) {
			Basis basis;
			Vector3 origin;
			if (bpv > 0) {
				basis.rows[0] = Vector3();
				basis.rows[1] = Vector3();
				basis.rows[2] = Vector3();
				const uint64_t w_base = (uint64_t)i * bpv;
				for (uint32_t k = 0; k < bpv; k++) {
					const real_t w = src_weights[w_base + k];
					if (w == 0) {
						continue;
					}
					const Transform3D &xf = xforms[src_bones[w_base + k]];
					basis.rows[0] += xf.basis.rows[0] * w;
					basis.rows[1] += xf.basis.rows[1] * w;
					basis.rows[2] += xf.basis.rows[2] * w;
					origin += xf.origin * w;
				}
			}

			const Vector3 pos = basis.xform(src_vertices[i]) + origin;
			const uint64_t texel = frame_base + surf.offset + i;
			if (job.half_positions) {
				_vat_write_half(job.positions, texel, pos.x, pos.y, pos.z, 1.0f);
			} else {
				_vat_write_float(job.positions, texel, pos.x, pos.y, pos.z, 1.0f);
			}

			if (aabb_started) {
				aabb.expand_to(pos);
			} else {
				aabb = AABB(pos, Vector3());
				aabb_started = true;
			}

			Vector3 normal = Vector3(0, 1, 0);
			if (src_normals) {
				normal = src_normals[i];
			}
			if (job.normals || job.tangents) {
				normal = _vat_normalized_or(basis.xform(normal), normal);
			}
			if (job.normals) {
				_vat_write_half(job.normals, texel, normal.x, normal.y, normal.z, 0.0f);
			}
			if (job.tangents) {
				Vector3 tangent = Vector3(1, 0, 0);
				float sign = 1.0f;
				if (src_tangents) {
					tangent = Vector3(src_tangents[i * 4 + 0], src_tangents[i * 4 + 1], src_tangents[i * 4 + 2]);
					sign = src_tangents[i * 4 + 3] < 0.0f ? -1.0f : 1.0f;
				}
				tangent = _vat_normalized_or(basis.xform(tangent), tangent);
				_vat_write_half(job.tangents, texel, tangent.x, tangent.y, tangent.z, sign);
			}
		}
	}

	job.frame_aabbs[p_frame] = aabb;
}

Transform3D _vat_read_pose(const float *p_src) {
	// 12 floats: a row-major 3x4 matrix, the same layout as a MultiMesh transform buffer.
	return Transform3D(
			Basis(p_src[0], p_src[1], p_src[2],
					p_src[4], p_src[5], p_src[6],
					p_src[8], p_src[9], p_src[10]),
			Vector3(p_src[3], p_src[7], p_src[11]));
}

void _vat_write_pose(float *p_dst, const Transform3D &p_xform) {
	for (int r = 0; r < 3; r++) {
		p_dst[r * 4 + 0] = p_xform.basis.rows[r][0];
		p_dst[r * 4 + 1] = p_xform.basis.rows[r][1];
		p_dst[r * 4 + 2] = p_xform.basis.rows[r][2];
		p_dst[r * 4 + 3] = p_xform.origin[r];
	}
}

} // namespace

Dictionary VertexAnimationBaker::bake(const Ref<Mesh> &p_mesh, const Ref<Skin> &p_skin, int p_bone_count, const PackedFloat32Array &p_poses, TextureFormat p_format, bool p_bake_normals, bool p_bake_tangents, int p_max_texture_width, const PackedStringArray &p_bone_names) {
	ERR_FAIL_COND_V_MSG(p_mesh.is_null(), Dictionary(), "VertexAnimationBaker: the mesh is null.");
	ERR_FAIL_COND_V_MSG(p_mesh->get_surface_count() <= 0, Dictionary(), "VertexAnimationBaker: the mesh has no surfaces.");
	ERR_FAIL_COND_V_MSG(p_bone_count <= 0, Dictionary(), "VertexAnimationBaker: bone_count must be greater than 0.");
	ERR_FAIL_INDEX_V_MSG((int)p_format, 2, Dictionary(), "VertexAnimationBaker: invalid texture format.");
	ERR_FAIL_COND_V_MSG(p_max_texture_width < 1 || p_max_texture_width > MAX_TEXTURE_SIZE, Dictionary(),
			vformat("VertexAnimationBaker: max_texture_width must be between 1 and %d.", MAX_TEXTURE_SIZE));

	const int64_t floats_per_pose = (int64_t)p_bone_count * FLOATS_PER_BONE;
	ERR_FAIL_COND_V_MSG(p_poses.is_empty(), Dictionary(), "VertexAnimationBaker: no poses given.");
	ERR_FAIL_COND_V_MSG(p_poses.size() % floats_per_pose != 0, Dictionary(),
			vformat("VertexAnimationBaker: poses has %d floats, which is not a multiple of bone_count * 12 (%d).", p_poses.size(), floats_per_pose));
	const int64_t frame_count = p_poses.size() / floats_per_pose;
	ERR_FAIL_COND_V_MSG(frame_count > MAX_TEXTURE_SIZE, Dictionary(),
			vformat("VertexAnimationBaker: %d poses is more than the maximum of %d.", frame_count, MAX_TEXTURE_SIZE));
	ERR_FAIL_COND_V_MSG(!p_bone_names.is_empty() && p_bone_names.size() != p_bone_count, Dictionary(),
			vformat("VertexAnimationBaker: bone_names has %d entries but bone_count is %d.", p_bone_names.size(), p_bone_count));

	// Resolve skin binds to skeleton bones the same way Skeleton3D does for a MeshInstance3D: a bind name wins over a
	// bind bone index. Unlike Skeleton3D (which falls back to bone 0 with an error), a bad bind fails the bake, since a
	// silently wrong crowd is harder to diagnose than an error at load time.
	LocalVector<int> bind_bones;
	LocalVector<Transform3D> bind_poses;
	if (p_skin.is_valid()) {
		const int bind_count = p_skin->get_bind_count();
		ERR_FAIL_COND_V_MSG(bind_count <= 0, Dictionary(), "VertexAnimationBaker: the skin has no binds.");
		bind_bones.resize(bind_count);
		bind_poses.resize(bind_count);
		for (int i = 0; i < bind_count; i++) {
			const StringName bind_name = p_skin->get_bind_name(i);
			int bone = -1;
			if (bind_name != StringName()) {
				ERR_FAIL_COND_V_MSG(p_bone_names.is_empty(), Dictionary(),
						vformat("VertexAnimationBaker: skin bind #%d is named '%s', so bone_names must be given (or use bake_from_skeleton()).", i, String(bind_name)));
				bone = (int)p_bone_names.find(String(bind_name));
				ERR_FAIL_COND_V_MSG(bone < 0, Dictionary(),
						vformat("VertexAnimationBaker: skin bind #%d is named '%s' but there is no bone by that name.", i, String(bind_name)));
			} else {
				bone = p_skin->get_bind_bone(i);
				ERR_FAIL_COND_V_MSG(bone < 0 || bone >= p_bone_count, Dictionary(),
						vformat("VertexAnimationBaker: skin bind #%d points at bone %d, but there are %d bones.", i, bone, p_bone_count));
			}
			bind_bones[i] = bone;
			bind_poses[i] = p_skin->get_bind_pose(i);
		}
	} else {
		// No skin: the poses are the skinning transforms themselves (bind i = bone i, identity bind poses).
		bind_bones.resize(p_bone_count);
		bind_poses.resize(p_bone_count);
		for (int i = 0; i < p_bone_count; i++) {
			bind_bones[i] = i;
			bind_poses[i] = Transform3D();
		}
	}
	const uint32_t bind_count = bind_bones.size();

	// Gather surfaces and validate their skin data before any work, so the bake loop itself cannot fail.
	const int surface_count = p_mesh->get_surface_count();
	LocalVector<VATSurface> surfaces;
	surfaces.resize(surface_count);
	uint64_t total_vertices = 0;
	int skinned_surfaces = 0;
	bool has_any_tangents = false;
	for (int s = 0; s < surface_count; s++) {
		const Array arrays = p_mesh->surface_get_arrays(s);
		ERR_FAIL_COND_V_MSG(arrays.size() != Mesh::ARRAY_MAX, Dictionary(), vformat("VertexAnimationBaker: surface %d has no vertex arrays.", s));
		VATSurface &surf = surfaces[s];
		const Vector<Vector3> vertices = arrays[Mesh::ARRAY_VERTEX];
		const Vector<Vector3> normals = arrays[Mesh::ARRAY_NORMAL];
		const Vector<float> tangents = arrays[Mesh::ARRAY_TANGENT];
		const Vector<int> bones = arrays[Mesh::ARRAY_BONES];
		const Vector<float> weights = arrays[Mesh::ARRAY_WEIGHTS];
		surf.vertices = vertices;
		surf.normals = normals;
		surf.tangents = tangents;
		surf.bones = bones;
		surf.weights = weights;
		surf.count = surf.vertices.size();
		surf.offset = (uint32_t)total_vertices;
		total_vertices += surf.count;
		ERR_FAIL_COND_V_MSG(surf.count == 0, Dictionary(), vformat("VertexAnimationBaker: surface %d has no vertices.", s));
		if (surf.tangents.size() == (int64_t)surf.count * 4) {
			has_any_tangents = true;
		}

		if (surf.bones.is_empty() && surf.weights.is_empty()) {
			// A rigid surface without skin data (e.g. a prop in the same mesh): baked at its rest position.
			surf.bones_per_vertex = 0;
			continue;
		}
		ERR_FAIL_COND_V_MSG(surf.bones.size() != surf.weights.size(), Dictionary(),
				vformat("VertexAnimationBaker: surface %d has %d bone indices but %d weights.", s, surf.bones.size(), surf.weights.size()));
		if (surf.bones.size() == (int64_t)surf.count * 4) {
			surf.bones_per_vertex = 4;
		} else if (surf.bones.size() == (int64_t)surf.count * 8) {
			surf.bones_per_vertex = 8;
		} else {
			ERR_FAIL_V_MSG(Dictionary(), vformat("VertexAnimationBaker: surface %d has %d bone indices for %d vertices (expected 4 or 8 per vertex).", s, surf.bones.size(), surf.count));
		}
		const int *bone_ptr = bones.ptr();
		const float *weight_ptr = weights.ptr();
		for (int64_t i = 0; i < bones.size(); i++) {
			if (weight_ptr[i] != 0.0f) {
				ERR_FAIL_COND_V_MSG(bone_ptr[i] < 0 || (uint32_t)bone_ptr[i] >= bind_count, Dictionary(),
						vformat("VertexAnimationBaker: surface %d vertex %d uses bone %d, but the skin has %d binds.", s, (int)(i / surf.bones_per_vertex), bone_ptr[i], bind_count));
			}
		}
		skinned_surfaces++;
	}
	ERR_FAIL_COND_V_MSG(skinned_surfaces == 0, Dictionary(), "VertexAnimationBaker: the mesh has no bone weights (ARRAY_BONES / ARRAY_WEIGHTS) to bake.");
	if (p_bake_tangents && !has_any_tangents) {
		WARN_PRINT("VertexAnimationBaker: tangents were requested but the mesh has none; a default tangent is baked.");
	}

	// Layout: all surfaces are concatenated into one atlas. A frame is rows_per_frame rows of texture_width texels;
	// global vertex g of frame f is at texel index f * rows_per_frame * width + g, i.e. (g % width, f * rows + g / width).
	const uint64_t width = MIN(total_vertices, (uint64_t)p_max_texture_width);
	const uint64_t rows_per_frame = (total_vertices + width - 1) / width;
	const uint64_t height = rows_per_frame * (uint64_t)frame_count;
	ERR_FAIL_COND_V_MSG(height > (uint64_t)MAX_TEXTURE_SIZE, Dictionary(),
			vformat("VertexAnimationBaker: %d poses x %d rows per pose needs a %d texel tall texture (maximum %d). Bake fewer poses or raise max_texture_width.",
					frame_count, rows_per_frame, height, MAX_TEXTURE_SIZE));

	const bool half_positions = p_format == TEXTURE_FORMAT_HALF;
	const uint64_t texel_count = width * height;
	const uint64_t position_bytes = texel_count * (half_positions ? 8 : 16);
	// Keep a single texture well below what Image and most drivers accept in one allocation.
	ERR_FAIL_COND_V_MSG(position_bytes > (uint64_t)1024 * 1024 * 1024, Dictionary(), "VertexAnimationBaker: the position texture would be larger than 1 GiB.");

	// Skinning transform per frame and bind: bone global pose * inverse bind pose, exactly what Skeleton3D sends to
	// the RenderingServer for GPU skinning.
	// 64-bit size, capped like the textures: a 32-bit product wraps for a big skin (300000 binds x 16384 poses) and the
	// writes below, indexed in 64 bits, would run past the end.
	const uint64_t skin_transform_count = (uint64_t)frame_count * (uint64_t)bind_count;
	ERR_FAIL_COND_V_MSG(skin_transform_count * sizeof(Transform3D) > (uint64_t)1024 * 1024 * 1024, Dictionary(),
			vformat("VertexAnimationBaker: %d poses x %d skin binds needs more than 1 GiB of skinning transforms. Bake fewer poses or use a skin with fewer binds.", frame_count, bind_count));
	LocalVector<Transform3D> skin_transforms;
	skin_transforms.resize((uint32_t)skin_transform_count);
	{
		const float *poses = p_poses.ptr();
		Transform3D *dst = skin_transforms.ptr();
		for (int64_t f = 0; f < frame_count; f++) {
			const float *frame_poses = poses + f * floats_per_pose;
			for (uint32_t b = 0; b < bind_count; b++) {
				dst[f * bind_count + b] = _vat_read_pose(frame_poses + (int64_t)bind_bones[b] * FLOATS_PER_BONE) * bind_poses[b];
			}
		}
	}

	Vector<uint8_t> position_data;
	Vector<uint8_t> normal_data;
	Vector<uint8_t> tangent_data;
	// Padding texels at the end of each frame's last row stay zero.
	ERR_FAIL_COND_V(position_data.resize(position_bytes) != OK, Dictionary());
	memset(position_data.ptrw(), 0, position_bytes);
	if (p_bake_normals) {
		ERR_FAIL_COND_V(normal_data.resize(texel_count * 8) != OK, Dictionary());
		memset(normal_data.ptrw(), 0, texel_count * 8);
	}
	if (p_bake_tangents) {
		ERR_FAIL_COND_V(tangent_data.resize(texel_count * 8) != OK, Dictionary());
		memset(tangent_data.ptrw(), 0, texel_count * 8);
	}

	LocalVector<AABB> frame_aabbs;
	frame_aabbs.resize((uint32_t)frame_count);

	VATBakeJob job;
	job.surfaces = surfaces.ptr();
	job.surface_count = surfaces.size();
	job.skin_transforms = skin_transforms.ptr();
	job.bind_count = bind_count;
	job.frame_texels = rows_per_frame * width;
	job.half_positions = half_positions;
	job.positions = position_data.ptrw();
	job.normals = p_bake_normals ? normal_data.ptrw() : nullptr;
	job.tangents = p_bake_tangents ? tangent_data.ptrw() : nullptr;
	job.frame_aabbs = frame_aabbs.ptr();

	// Frames are independent and write disjoint texel ranges, so they parallelize without locks. Small bakes stay on
	// the calling thread, where the task overhead would dominate.
	if (frame_count > 1 && total_vertices * (uint64_t)frame_count >= 16384) {
		WorkerThreadPool::GroupID group = WorkerThreadPool::get_singleton()->add_native_group_task(&_vat_bake_frame, &job, (int)frame_count, -1, true, String("VertexAnimationBaker"));
		WorkerThreadPool::get_singleton()->wait_for_group_task_completion(group);
	} else {
		for (int64_t f = 0; f < frame_count; f++) {
			_vat_bake_frame(&job, (uint32_t)f);
		}
	}

	AABB aabb = frame_aabbs[0];
	for (uint32_t f = 1; f < frame_aabbs.size(); f++) {
		aabb.merge_with(frame_aabbs[f]);
	}
	// A flat or single-point result would give the MultiMesh a zero-size AABB, which culls unreliably.
	aabb = aabb.grow(0.001);

	Dictionary result;
	Ref<Image> position_image = Image::create_from_data((int)width, (int)height, false, half_positions ? Image::FORMAT_RGBAH : Image::FORMAT_RGBAF, position_data);
	ERR_FAIL_COND_V(position_image.is_null(), Dictionary());
	result["position_texture"] = ImageTexture::create_from_image(position_image);
	if (p_bake_normals) {
		Ref<Image> normal_image = Image::create_from_data((int)width, (int)height, false, Image::FORMAT_RGBAH, normal_data);
		ERR_FAIL_COND_V(normal_image.is_null(), Dictionary());
		result["normal_texture"] = ImageTexture::create_from_image(normal_image);
	} else {
		result["normal_texture"] = Variant();
	}
	if (p_bake_tangents) {
		Ref<Image> tangent_image = Image::create_from_data((int)width, (int)height, false, Image::FORMAT_RGBAH, tangent_data);
		ERR_FAIL_COND_V(tangent_image.is_null(), Dictionary());
		result["tangent_texture"] = ImageTexture::create_from_image(tangent_image);
	} else {
		result["tangent_texture"] = Variant();
	}

	PackedInt32Array offsets;
	PackedInt32Array counts;
	offsets.resize(surface_count);
	counts.resize(surface_count);
	for (int s = 0; s < surface_count; s++) {
		offsets.set(s, (int32_t)surfaces[s].offset);
		counts.set(s, (int32_t)surfaces[s].count);
	}

	result["frame_count"] = (int)frame_count;
	result["rows_per_frame"] = (int)rows_per_frame;
	result["texture_width"] = (int)width;
	result["texture_height"] = (int)height;
	result["vertex_count"] = (int)total_vertices;
	result["surface_vertex_offsets"] = offsets;
	result["surface_vertex_counts"] = counts;
	result["aabb"] = aabb;
	result["texture_format"] = (int)p_format;
	return result;
}

PackedFloat32Array VertexAnimationBaker::capture_skeleton_pose(Skeleton3D *p_skeleton) {
	ERR_FAIL_NULL_V_MSG(p_skeleton, PackedFloat32Array(), "VertexAnimationBaker: the skeleton is null.");
	const int bone_count = p_skeleton->get_bone_count();
	ERR_FAIL_COND_V_MSG(bone_count <= 0, PackedFloat32Array(), "VertexAnimationBaker: the skeleton has no bones.");

	PackedFloat32Array pose;
	pose.resize(bone_count * FLOATS_PER_BONE);
	float *dst = pose.ptrw();
	for (int b = 0; b < bone_count; b++) {
		// get_bone_global_pose() recomputes dirty global poses, so a pose set just before this call is picked up.
		_vat_write_pose(dst + b * FLOATS_PER_BONE, p_skeleton->get_bone_global_pose(b));
	}
	return pose;
}

Dictionary VertexAnimationBaker::bake_from_skeleton(const Ref<Mesh> &p_mesh, const Ref<Skin> &p_skin, Skeleton3D *p_skeleton, const Array &p_poses, TextureFormat p_format, bool p_bake_normals, bool p_bake_tangents, int p_max_texture_width) {
	ERR_FAIL_NULL_V_MSG(p_skeleton, Dictionary(), "VertexAnimationBaker: the skeleton is null.");
	const int bone_count = p_skeleton->get_bone_count();
	ERR_FAIL_COND_V_MSG(bone_count <= 0, Dictionary(), "VertexAnimationBaker: the skeleton has no bones.");
	const int64_t floats_per_pose = (int64_t)bone_count * FLOATS_PER_BONE;

	PackedFloat32Array poses;
	if (p_poses.is_empty()) {
		poses = capture_skeleton_pose(p_skeleton);
	} else {
		ERR_FAIL_COND_V_MSG(p_poses.size() > MAX_TEXTURE_SIZE, Dictionary(),
				vformat("VertexAnimationBaker: %d poses is more than the maximum of %d.", p_poses.size(), MAX_TEXTURE_SIZE));
		poses.resize(p_poses.size() * floats_per_pose);
		float *dst = poses.ptrw();
		for (int f = 0; f < p_poses.size(); f++) {
			const Variant &entry = p_poses[f];
			float *frame_dst = dst + f * floats_per_pose;
			if (entry.get_type() == Variant::PACKED_FLOAT32_ARRAY) {
				const PackedFloat32Array packed = entry;
				ERR_FAIL_COND_V_MSG(packed.size() != floats_per_pose, Dictionary(),
						vformat("VertexAnimationBaker: pose %d has %d floats, expected %d (12 per bone).", f, packed.size(), floats_per_pose));
				memcpy(frame_dst, packed.ptr(), floats_per_pose * sizeof(float));
			} else if (entry.get_type() == Variant::ARRAY) {
				const Array xforms = entry;
				ERR_FAIL_COND_V_MSG(xforms.size() != bone_count, Dictionary(),
						vformat("VertexAnimationBaker: pose %d has %d transforms, expected one per bone (%d).", f, xforms.size(), bone_count));
				for (int b = 0; b < bone_count; b++) {
					ERR_FAIL_COND_V_MSG(xforms[b].get_type() != Variant::TRANSFORM3D, Dictionary(),
							vformat("VertexAnimationBaker: pose %d entry %d is not a Transform3D.", f, b));
					_vat_write_pose(frame_dst + b * FLOATS_PER_BONE, xforms[b]);
				}
			} else {
				ERR_FAIL_V_MSG(Dictionary(), vformat("VertexAnimationBaker: pose %d must be a PackedFloat32Array or an Array of Transform3D.", f));
			}
		}
	}

	// Same default as MeshInstance3D: without an explicit skin, bind every bone to the inverse of its global rest.
	Ref<Skin> skin = p_skin;
	if (skin.is_null()) {
		skin = p_skeleton->create_skin_from_rest_transforms();
	}

	PackedStringArray bone_names;
	bone_names.resize(bone_count);
	for (int b = 0; b < bone_count; b++) {
		bone_names.set(b, p_skeleton->get_bone_name(b));
	}

	return bake(p_mesh, skin, bone_count, poses, p_format, p_bake_normals, p_bake_tangents, p_max_texture_width, bone_names);
}

String VertexAnimationBaker::get_shader_code(BitField<ShaderFeature> p_features) {
	const bool normals = p_features.has_flag(SHADER_FEATURE_NORMALS);
	const bool tangents = normals && p_features.has_flag(SHADER_FEATURE_TANGENTS);
	const bool normal_map = p_features.has_flag(SHADER_FEATURE_NORMAL_MAP);
	const bool alpha_scissor = p_features.has_flag(SHADER_FEATURE_ALPHA_SCISSOR);

	String code;
	code += "// Generated by VertexAnimationBaker (Concept Engine): vertex animation texture playback for MultiMesh crowds.\n";
	code += "// Per-instance data (MultiMesh custom data, read as INSTANCE_CUSTOM):\n";
	code += "//   r = frame A, g = frame B (whole frame numbers; rounded and clamped to the baked range),\n";
	code += "//   b = blend from frame A to frame B (0..1), a = free for your own use.\n";
	code += "shader_type spatial;\n\n";

	code += "uniform sampler2D vat_position_texture : filter_nearest, repeat_disable, hint_default_black;\n";
	if (normals) {
		code += "uniform sampler2D vat_normal_texture : filter_nearest, repeat_disable, hint_default_black;\n";
	}
	if (tangents) {
		code += "uniform sampler2D vat_tangent_texture : filter_nearest, repeat_disable, hint_default_black;\n";
	}
	code += "uniform int vat_texture_width = 1;\n";
	code += "uniform int vat_rows_per_frame = 1;\n";
	code += "uniform int vat_frame_count = 1;\n";
	code += "// First texel of this surface within a frame (one material per mesh surface).\n";
	code += "uniform int vat_vertex_offset = 0;\n\n";

	code += "uniform vec4 albedo : source_color = vec4(1.0);\n";
	code += "uniform sampler2D texture_albedo : source_color, hint_default_white, filter_linear_mipmap, repeat_enable;\n";
	code += "uniform float metallic : hint_range(0.0, 1.0) = 0.0;\n";
	code += "uniform sampler2D texture_metallic : hint_default_white, filter_linear_mipmap, repeat_enable;\n";
	code += "uniform vec4 metallic_texture_channel = vec4(1.0, 0.0, 0.0, 0.0);\n";
	code += "uniform float roughness : hint_range(0.0, 1.0) = 1.0;\n";
	code += "uniform sampler2D texture_roughness : hint_roughness_r, filter_linear_mipmap, repeat_enable;\n";
	code += "uniform vec4 roughness_texture_channel = vec4(1.0, 0.0, 0.0, 0.0);\n";
	code += "uniform float specular : hint_range(0.0, 1.0) = 0.5;\n";
	code += "uniform vec3 uv1_scale = vec3(1.0);\n";
	code += "uniform vec3 uv1_offset = vec3(0.0);\n";
	if (normal_map) {
		code += "uniform sampler2D texture_normal : hint_roughness_normal, filter_linear_mipmap, repeat_enable;\n";
		code += "uniform float normal_scale : hint_range(-16.0, 16.0) = 1.0;\n";
	}
	if (alpha_scissor) {
		code += "uniform float alpha_scissor_threshold : hint_range(0.0, 1.0) = 0.5;\n";
	}
	code += "\n";

	code += "ivec2 vat_texel(int p_vertex, int p_frame) {\n";
	code += "\tint width = max(vat_texture_width, 1);\n";
	code += "\treturn ivec2(p_vertex % width, p_frame * vat_rows_per_frame + p_vertex / width);\n";
	code += "}\n\n";

	code += "void vertex() {\n";
	code += "\tUV = UV * uv1_scale.xy + uv1_offset.xy;\n";
	code += "\tint vat_last = max(vat_frame_count - 1, 0);\n";
	code += "\tint vat_vertex = VERTEX_ID + vat_vertex_offset;\n";
	code += "\tivec2 texel_a = vat_texel(vat_vertex, clamp(int(round(INSTANCE_CUSTOM.r)), 0, vat_last));\n";
	code += "\tivec2 texel_b = vat_texel(vat_vertex, clamp(int(round(INSTANCE_CUSTOM.g)), 0, vat_last));\n";
	code += "\tfloat vat_blend = clamp(INSTANCE_CUSTOM.b, 0.0, 1.0);\n";
	code += "\tVERTEX = mix(texelFetch(vat_position_texture, texel_a, 0).xyz, texelFetch(vat_position_texture, texel_b, 0).xyz, vat_blend);\n";
	if (normals) {
		code += "\tNORMAL = normalize(mix(texelFetch(vat_normal_texture, texel_a, 0).xyz, texelFetch(vat_normal_texture, texel_b, 0).xyz, vat_blend));\n";
	}
	if (tangents) {
		code += "\tvec4 vat_tangent_a = texelFetch(vat_tangent_texture, texel_a, 0);\n";
		code += "\tTANGENT = normalize(mix(vat_tangent_a.xyz, texelFetch(vat_tangent_texture, texel_b, 0).xyz, vat_blend));\n";
		// Same reconstruction Godot uses when it decodes vertex tangents: binormal = cross(normal, tangent) * sign.
		code += "\tBINORMAL = normalize(cross(NORMAL, TANGENT) * (vat_tangent_a.w < 0.0 ? -1.0 : 1.0));\n";
	}
	code += "}\n\n";

	code += "void fragment() {\n";
	code += "\tvec4 albedo_tex = texture(texture_albedo, UV);\n";
	code += "\tALBEDO = albedo.rgb * albedo_tex.rgb;\n";
	code += "\tMETALLIC = metallic * dot(texture(texture_metallic, UV), metallic_texture_channel);\n";
	code += "\tROUGHNESS = roughness * dot(texture(texture_roughness, UV), roughness_texture_channel);\n";
	code += "\tSPECULAR = specular;\n";
	if (normal_map) {
		code += "\tNORMAL_MAP = texture(texture_normal, UV).rgb;\n";
		code += "\tNORMAL_MAP_DEPTH = normal_scale;\n";
	}
	if (alpha_scissor) {
		code += "\tALPHA = albedo.a * albedo_tex.a;\n";
		code += "\tALPHA_SCISSOR_THRESHOLD = alpha_scissor_threshold;\n";
	}
	code += "}\n";
	return code;
}

static Vector4 _vat_texture_channel_mask(BaseMaterial3D::TextureChannel p_channel) {
	switch (p_channel) {
		case BaseMaterial3D::TEXTURE_CHANNEL_GREEN:
			return Vector4(0, 1, 0, 0);
		case BaseMaterial3D::TEXTURE_CHANNEL_BLUE:
			return Vector4(0, 0, 1, 0);
		case BaseMaterial3D::TEXTURE_CHANNEL_ALPHA:
			return Vector4(0, 0, 0, 1);
		case BaseMaterial3D::TEXTURE_CHANNEL_GRAYSCALE:
			return Vector4(0.3333333, 0.3333333, 0.3333333, 0);
		default:
			return Vector4(1, 0, 0, 0);
	}
}

Array VertexAnimationBaker::create_materials(const Dictionary &p_bake_result, const Array &p_source_materials, BitField<ShaderFeature> p_features) {
	ERR_FAIL_COND_V_MSG(!p_bake_result.has("position_texture") || !p_bake_result.has("surface_vertex_offsets"), Array(),
			"VertexAnimationBaker: create_materials() needs a dictionary returned by bake() or bake_from_skeleton().");
	const Ref<Texture2D> position_texture = p_bake_result["position_texture"];
	ERR_FAIL_COND_V_MSG(position_texture.is_null(), Array(), "VertexAnimationBaker: the bake result has no position texture.");
	const Ref<Texture2D> normal_texture = p_bake_result.get("normal_texture", Variant());
	const Ref<Texture2D> tangent_texture = p_bake_result.get("tangent_texture", Variant());
	const PackedInt32Array offsets = p_bake_result["surface_vertex_offsets"];

	// Only use what was baked: a shader that reads an unbaked texture would get black (zero) normals.
	BitField<ShaderFeature> features = p_features;
	if (features.has_flag(SHADER_FEATURE_NORMALS) && normal_texture.is_null()) {
		WARN_PRINT("VertexAnimationBaker: normals were requested but not baked; the rest normals are used.");
		features.clear_flag(SHADER_FEATURE_NORMALS);
	}
	if (features.has_flag(SHADER_FEATURE_TANGENTS) && (tangent_texture.is_null() || !features.has_flag(SHADER_FEATURE_NORMALS))) {
		WARN_PRINT("VertexAnimationBaker: tangents were requested but tangents or normals were not baked; the rest tangents are used.");
		features.clear_flag(SHADER_FEATURE_TANGENTS);
	}

	// One Shader shared by every surface material, so the pipeline is compiled once.
	Ref<Shader> shader;
	shader.instantiate();
	shader->set_code(get_shader_code(features));

	Array materials;
	for (int s = 0; s < offsets.size(); s++) {
		Ref<ShaderMaterial> material;
		material.instantiate();
		material->set_shader(shader);
		material->set_shader_parameter(SNAME("vat_position_texture"), position_texture);
		if (features.has_flag(SHADER_FEATURE_NORMALS)) {
			material->set_shader_parameter(SNAME("vat_normal_texture"), normal_texture);
		}
		if (features.has_flag(SHADER_FEATURE_TANGENTS)) {
			material->set_shader_parameter(SNAME("vat_tangent_texture"), tangent_texture);
		}
		material->set_shader_parameter(SNAME("vat_texture_width"), (int)p_bake_result.get("texture_width", 1));
		material->set_shader_parameter(SNAME("vat_rows_per_frame"), (int)p_bake_result.get("rows_per_frame", 1));
		material->set_shader_parameter(SNAME("vat_frame_count"), (int)p_bake_result.get("frame_count", 1));
		material->set_shader_parameter(SNAME("vat_vertex_offset"), offsets[s]);

		const Ref<BaseMaterial3D> source = s < p_source_materials.size() ? Ref<BaseMaterial3D>(p_source_materials[s]) : Ref<BaseMaterial3D>();
		if (source.is_valid()) {
			material->set_shader_parameter(SNAME("albedo"), source->get_albedo());
			material->set_shader_parameter(SNAME("texture_albedo"), source->get_texture(BaseMaterial3D::TEXTURE_ALBEDO));
			material->set_shader_parameter(SNAME("metallic"), source->get_metallic());
			material->set_shader_parameter(SNAME("texture_metallic"), source->get_texture(BaseMaterial3D::TEXTURE_METALLIC));
			material->set_shader_parameter(SNAME("metallic_texture_channel"), _vat_texture_channel_mask(source->get_metallic_texture_channel()));
			material->set_shader_parameter(SNAME("roughness"), source->get_roughness());
			material->set_shader_parameter(SNAME("texture_roughness"), source->get_texture(BaseMaterial3D::TEXTURE_ROUGHNESS));
			material->set_shader_parameter(SNAME("roughness_texture_channel"), _vat_texture_channel_mask(source->get_roughness_texture_channel()));
			material->set_shader_parameter(SNAME("specular"), source->get_specular());
			material->set_shader_parameter(SNAME("uv1_scale"), source->get_uv1_scale());
			material->set_shader_parameter(SNAME("uv1_offset"), source->get_uv1_offset());
			if (features.has_flag(SHADER_FEATURE_NORMAL_MAP) && source->get_feature(BaseMaterial3D::FEATURE_NORMAL_MAPPING)) {
				material->set_shader_parameter(SNAME("texture_normal"), source->get_texture(BaseMaterial3D::TEXTURE_NORMAL));
				material->set_shader_parameter(SNAME("normal_scale"), source->get_normal_scale());
			}
			if (features.has_flag(SHADER_FEATURE_ALPHA_SCISSOR)) {
				material->set_shader_parameter(SNAME("alpha_scissor_threshold"), source->get_alpha_scissor_threshold());
			}
		}
		materials.push_back(material);
	}
	return materials;
}

void VertexAnimationBaker::_bind_methods() {
	ClassDB::bind_static_method("VertexAnimationBaker", D_METHOD("bake", "mesh", "skin", "bone_count", "poses", "format", "bake_normals", "bake_tangents", "max_texture_width", "bone_names"), &VertexAnimationBaker::bake, DEFVAL(TEXTURE_FORMAT_FLOAT), DEFVAL(true), DEFVAL(false), DEFVAL(DEFAULT_TEXTURE_WIDTH), DEFVAL(PackedStringArray()));
	ClassDB::bind_static_method("VertexAnimationBaker", D_METHOD("bake_from_skeleton", "mesh", "skin", "skeleton", "poses", "format", "bake_normals", "bake_tangents", "max_texture_width"), &VertexAnimationBaker::bake_from_skeleton, DEFVAL(TEXTURE_FORMAT_FLOAT), DEFVAL(true), DEFVAL(false), DEFVAL(DEFAULT_TEXTURE_WIDTH));
	ClassDB::bind_static_method("VertexAnimationBaker", D_METHOD("capture_skeleton_pose", "skeleton"), &VertexAnimationBaker::capture_skeleton_pose);
	ClassDB::bind_static_method("VertexAnimationBaker", D_METHOD("get_shader_code", "features"), &VertexAnimationBaker::get_shader_code, DEFVAL(SHADER_FEATURE_NORMALS));
	ClassDB::bind_static_method("VertexAnimationBaker", D_METHOD("create_materials", "bake_result", "source_materials", "features"), &VertexAnimationBaker::create_materials, DEFVAL(Array()), DEFVAL(SHADER_FEATURE_NORMALS));

	BIND_ENUM_CONSTANT(TEXTURE_FORMAT_FLOAT);
	BIND_ENUM_CONSTANT(TEXTURE_FORMAT_HALF);

	BIND_BITFIELD_FLAG(SHADER_FEATURE_NORMALS);
	BIND_BITFIELD_FLAG(SHADER_FEATURE_TANGENTS);
	BIND_BITFIELD_FLAG(SHADER_FEATURE_NORMAL_MAP);
	BIND_BITFIELD_FLAG(SHADER_FEATURE_ALPHA_SCISSOR);
}
