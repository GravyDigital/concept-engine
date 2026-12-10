/**************************************************************************/
/*  vertex_animation_baker.h                                              */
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

#pragma once

// Concept Engine: vertex animation texture (VAT) baker for cheap distant crowds.
// A skinned MeshInstance3D costs a compute skinning dispatch per surface and is never auto-instanced in Forward+,
// so many far-away soldiers get expensive. This class CPU-skins a mesh for a set of poses once (at load time) into
// float textures, and generates a spatial shader that replays those poses on a MultiMesh: one instanced draw per
// surface, no skeleton, no compute skinning. Nothing here runs unless a script calls it.

#include "core/object/ref_counted.h"
#include "core/variant/type_info.h"

class Mesh;
class Skin;
class Skeleton3D;

class VertexAnimationBaker : public RefCounted {
	GDCLASS(VertexAnimationBaker, RefCounted);

public:
	enum TextureFormat {
		TEXTURE_FORMAT_FLOAT, // Image::FORMAT_RGBAF, 16 bytes per texel.
		TEXTURE_FORMAT_HALF, // Image::FORMAT_RGBAH, 8 bytes per texel.
	};

	enum ShaderFeature {
		SHADER_FEATURE_NORMALS = 1,
		SHADER_FEATURE_TANGENTS = 2,
		SHADER_FEATURE_NORMAL_MAP = 4,
		SHADER_FEATURE_ALPHA_SCISSOR = 8,
	};

	// Most GPUs (and the Vulkan limits Godot targets on desktop) support 16384 texels per side.
	static constexpr int MAX_TEXTURE_SIZE = 16384;
	static constexpr int DEFAULT_TEXTURE_WIDTH = 4096;
	static constexpr int FLOATS_PER_BONE = 12;

protected:
	static void _bind_methods();

public:
	static Dictionary bake(const Ref<Mesh> &p_mesh, const Ref<Skin> &p_skin, int p_bone_count, const PackedFloat32Array &p_poses, TextureFormat p_format = TEXTURE_FORMAT_FLOAT, bool p_bake_normals = true, bool p_bake_tangents = false, int p_max_texture_width = DEFAULT_TEXTURE_WIDTH, const PackedStringArray &p_bone_names = PackedStringArray());
	static Dictionary bake_from_skeleton(const Ref<Mesh> &p_mesh, const Ref<Skin> &p_skin, Skeleton3D *p_skeleton, const Array &p_poses, TextureFormat p_format = TEXTURE_FORMAT_FLOAT, bool p_bake_normals = true, bool p_bake_tangents = false, int p_max_texture_width = DEFAULT_TEXTURE_WIDTH);
	static PackedFloat32Array capture_skeleton_pose(Skeleton3D *p_skeleton);

	static String get_shader_code(BitField<ShaderFeature> p_features = SHADER_FEATURE_NORMALS);
	static Array create_materials(const Dictionary &p_bake_result, const Array &p_source_materials = Array(), BitField<ShaderFeature> p_features = SHADER_FEATURE_NORMALS);
};

VARIANT_ENUM_CAST(VertexAnimationBaker::TextureFormat);
VARIANT_BITFIELD_CAST(VertexAnimationBaker::ShaderFeature);
