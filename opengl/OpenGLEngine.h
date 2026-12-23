/*=====================================================================
OpenGLEngine.h
--------------
Copyright Glare Technologies Limited 2023 -
=====================================================================*/
#pragma once


#include "BasicOpenGLTypes.h"
#include "OpenGLMeshRenderData.h"
#include "OpenGLTexture.h"
#include "OpenGLProgram.h"
#include "GLMemUsage.h"
#include "ShadowMapping.h"
#include "VertexBufferAllocator.h"
#include "DrawIndirectBuffer.h"
#include "UniformBufOb.h"
#include "VBO.h"
#include "VAO.h"
#include "SSBO.h"
#include "OpenGLCircularBuffer.h"
#include "AsyncTextureLoader.h"
#include "TextureAllocator.h"
#include "../graphics/colour3.h"
#include "../graphics/Colour4f.h"
#include "../graphics/BatchedMesh.h"
#include "../graphics/ImageMap.h"
#include "../physics/jscol_aabbox.h"
#include "../maths/vec2.h"
#include "../maths/vec3.h"
#include "../maths/Matrix2.h"
#include "../maths/matrix3.h"
#include "../maths/plane.h"
#include "../maths/Matrix4f.h"
#include "../maths/PCG32.h"
#include "../maths/Quat.h"
#include "../maths/Rect2.h"
#include "../maths/Vec4f.h"
#include "../utils/Timer.h"
#include "../utils/Vector.h"
#include "../utils/Reference.h"
#include "../utils/ThreadSafeRefCounted.h"
#include "../utils/PrintOutput.h"
#include "../utils/ManagerWithCache.h"
#include "../utils/ThreadManager.h"
#include "../utils/SmallArray.h"
#include "../utils/Array.h"
#include "../utils/Mutex.h"
#include "../utils/LinearIterSet.h"
#include "../utils/UniqueRef.h"
#include "../utils/ArrayRef.h"
#include "../utils/AtomicInt.h"
#include "../physics/HashedGrid2.h"
#include <assert.h>
#include <unordered_set>
#include <set>
namespace Indigo { class Mesh; }
namespace glare { class TaskManager; }
namespace glare { class TaskGroup; }
namespace glare { class Task; }
class Map2D;
class TextureServer;
class UInt8ComponentValueTraits;
class TerrainSystem;
class RenderBuffer;
class AsyncFrameGrabber;
class Query;
class TimestampQuery;
class BufferedTimeElapsedQuery;
class GaussianSplatRenderer;
class ParticleRenderer;
class SSRBlurPyramid;
class SSRBlurPyramidTextures;
class IrradianceProbes;
namespace glare { class BestFitAllocator; }
template <class V, class VTraits> class ImageMap;



struct OpenGLUniformVal // variant class
{
	OpenGLUniformVal() {}
	OpenGLUniformVal(int i) : intval(i) {}
	union
	{
		Vec3f vec3;
		Vec2f vec2;
		int intval;
		float floatval;
	};
};


class OpenGLMaterial
{
public:
	GLARE_ALIGNED_16_NEW_DELETE

	OpenGLMaterial()
	:	transparent(false),
		hologram(false),
		albedo_linear_rgb(0.7f, 0.7f, 0.7f),
		transmission_albedo_linear_rgb(0.7f, 0.7f, 0.7f),
		alpha(1.f),
		emission_linear_rgb(0.7f, 0.7f, 0.7f),
		emission_scale(0.f),
		uniform_flags(0),
		roughness(0.5f),
		tex_matrix(1,0,0,1),
		tex_translation(0,0),
		userdata(0),
		fresnel_scale(0.5f),
		metallic_frac(0.f),
		gen_planar_uvs(false),
		draw_planar_uv_grid(false),
		convert_albedo_from_srgb(false),
		imposter(false),
		imposterable(false),
		use_wind_vert_shader(false),
		simple_double_sided(false),
		fancy_double_sided(false),
		materialise_effect(false),
		cast_shadows(true),
		geomorphing(false),
		water(false),
		terrain(false),
		imposter_tex_has_multiple_angles(false),
		decal(false),
		alpha_punch_through(false),
		participating_media(false),
		alpha_blend(false),
		splat_cloud(false),
		allow_alpha_test(true),
		sdf_text(false),
		combined(false),
		overlay_target_is_nonlinear(true),
		overlay_show_just_tex_rgb(false),
		overlay_show_just_tex_w(false),
		overlay_show_ssr_trace_class(false),
		draw_into_depth_buffer(false),
		auto_assign_shader(true),
		begin_fade_out_distance(100.f),
		end_fade_out_distance(120.f),
		materialise_lower_z(0),
		materialise_upper_z(1),
		materialise_start_time(-20000),
		dopacity_dt(0),
		material_data_index(-1)
	{}

	Colour3f albedo_linear_rgb; // First approximation to material colour.  Linear sRGB.
	float alpha; // Used for transparent mats.
	Colour3f transmission_albedo_linear_rgb; // Linear sRGB.
	Colour3f emission_linear_rgb; // Linear sRGB in [0, 1]
	float emission_scale; // [0, inf).  Spectral radiance * 1.0e-9

	bool imposter; // Use imposter shader?
	bool imposterable; // Fade out with distance, for transition to imposter.
	bool transparent; // Material is transparent (e.g. glass).  Should use transparent shader.
	bool hologram; // E.g. just emission, no light scattering.  Affects handling in transparent_frag_shader.glsl.
	bool gen_planar_uvs; // Generate planar UVs.  Useful for voxels.
	bool draw_planar_uv_grid;
	bool convert_albedo_from_srgb; // If true, diffuse colour (including texture colour) is treated as non-linear sRGB, and manually converted to linear sRGB in fragment shader.  Not needed when using a sRGB texture type.  
	// convert_albedo_from_srgb is unfortunately needed for GPU-decoded video frame textures, which are sRGB but not marked as sRGB.
	bool use_wind_vert_shader;
	bool simple_double_sided; // If false, back-face culling is done on this material.  If true, back face is rendered like front face.
	bool fancy_double_sided; // Are we using BACKFACE_ALBEDO_TEX and TRANSMISSION_TEX?  For leaves etc.
	bool materialise_effect;
	bool cast_shadows;
	bool geomorphing;
	bool water;
	bool terrain;
	bool imposter_tex_has_multiple_angles;
	bool decal;
	bool alpha_punch_through; // For WebGL: material writes alpha zero, to punch a hole in the canvas so an HTML element positioned under the canvas shows through.
	// The material must not be alpha-tested, see drawAlphaPunchThroughObjects().
	bool participating_media;
	bool alpha_blend;
	bool splat_cloud; // Gaussian splat cloud.  Drawn in drawSplatClouds(), which orders whole clouds back-to-front against each other; see GaussianSplatRenderer.
	bool allow_alpha_test; // Alpha test (discard) will be done if albedo_texture has alpha.
	bool sdf_text;
	bool combined; // Is this a material on a combined object, consisting of multiple objects combined into a single object, using an atlas texture.
	bool overlay_target_is_nonlinear;
	bool overlay_show_just_tex_rgb;
	bool overlay_show_just_tex_w;
	bool overlay_show_ssr_trace_class; // Debug view of the SSR trace output: colours each texel by whether its trace hit, went out over the sky, or is unknown.  See overlay_frag_shader.glsl.

	bool auto_assign_shader; // If true, assign a shader prog in assignShaderProgToMaterial(), e.g. when object is added or objectMaterialsUpdated() is called.  True by default.

	bool draw_into_depth_buffer; // Internal

	Reference<OpenGLTexture> albedo_texture;
	Reference<OpenGLTexture> metallic_roughness_texture; // The metallic value is read from the blue channel, the roughness value is read from the green channel.
	Reference<OpenGLTexture> lightmap_texture;
	Reference<OpenGLTexture> backface_albedo_texture;
	Reference<OpenGLTexture> transmission_texture;
	Reference<OpenGLTexture> emission_texture;
	Reference<OpenGLTexture> normal_map;
	Reference<OpenGLTexture> combined_array_texture;

	Reference<OpenGLProgram> shader_prog;
	Reference<OpenGLProgram> depth_draw_shader_prog;

	Matrix2f tex_matrix;
	Vec2f tex_translation;

	int uniform_flags;

	float roughness;
	float fresnel_scale;
	float metallic_frac;
	float begin_fade_out_distance; // Used when imposterable is true
	float end_fade_out_distance; // Used when imposterable is true

	float materialise_lower_z;
	float materialise_upper_z;
	float materialise_start_time; // For participating media and decals which use dopacity_dt: spawn time

	float dopacity_dt;

	uint64 userdata;

	// Kind-of user-data.
	OpenGLTextureKey tex_path;
	OpenGLTextureKey metallic_roughness_tex_path;
	OpenGLTextureKey lightmap_path;
	OpenGLTextureKey emission_tex_path;
	OpenGLTextureKey normal_map_path;

	js::Vector<OpenGLUniformVal, 16> user_uniform_vals;

	int material_data_index;
};


#ifdef _WIN32
#pragma warning(push)
#pragma warning(disable:4324) // Disable 'structure was padded due to __declspec(align())' warning.
#endif


struct GLObjectAnimNodeData
{
	GLARE_ALIGNED_16_NEW_DELETE

	GLObjectAnimNodeData() : procedural_transform(Matrix4f::identity()), procedural_rot_mask(0), procedural_rot(Quatf::identity()) {}

	Matrix4f node_hierarchical_to_object; // The overall transformation from bone space to object space, computed by walking up the node hierarchy.  Ephemeral data computed every frame.
	Matrix4f last_pre_proc_to_object; // Same as node_hierarchical_to_object, but without procedural_transform applied.
	Quatf last_rot;
	Matrix4f procedural_transform;

	Quatf procedural_rot; // A procedural rotation.
	uint32 procedural_rot_mask; // 0 to apply the animation rotation, 0xFFFFFFFF to apply the procedural rotation instead.
};


struct GlInstanceInfo
{
	Matrix4f to_world; // For imposters, this will not have rotation baked in.
	js::AABBox aabb_ws;
};


// program_index_and_flags:
// Bit 31: program has finished building (async linking has completed etc.)
// Bit 30: program uses GPU-resident rendering: set if the program supports GPU-resident rendering, AND use_ob_and_mat_data_gpu_resident is true.
// Bit 29: material is transparent
// Bit 28: material is water
// Bit 27: material is a decal
// Bit 26: material is alpha blended
// Bit 25: material is alpha tested (foliage etc..)
// Bit 24: material is alpha-punching.  (Punches a hole in the canvas alpha)
// Bits 22-23: face culling type (0 = none, 1 = cull backface, 2 = cull frontface).  (has to go last)
// Bits 0-21: program index
#define PROGRAM_FINISHED_BUILDING_BITFLAG				(1u << 31)
#define PROG_USE_GPU_RESIDENT_BITFLAG					(1u << 30)
#define MATERIAL_TRANSPARENT_BITFLAG					(1u << 29)
#define MATERIAL_WATER_BITFLAG							(1u << 28)
#define MATERIAL_DECAL_BITFLAG							(1u << 27)
#define MATERIAL_ALPHA_BLEND_BITFLAG					(1u << 26)
#define MATERIAL_ALPHA_TEST_BITFLAG						(1u << 25)
#define MATERIAL_ALPHA_PUNCH_THROUGH_BITFLAG			(1u << 24)

#define MATERIAL_FACE_CULLING_BIT_INDEX					22u
#define ISOLATE_FACE_CULLING_MASK						((1u << 22u) | (1u << 23u))
#define ISOLATE_PROG_INDEX_MASK							0x003FFFFF // Zero out top 10 bits
#define ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK		0x00FFFFFF // Zero out top 8 bits

#define CULL_BACKFACE_BITS								1u
#define CULL_FRONTFACE_BITS								2u

#define SHIFTED_CULL_BACKFACE_BITS						(CULL_BACKFACE_BITS  << MATERIAL_FACE_CULLING_BIT_INDEX)
#define SHIFTED_CULL_FRONTFACE_BITS						(CULL_FRONTFACE_BITS << MATERIAL_FACE_CULLING_BIT_INDEX)


static_assert((0xFFFFFFFFu >> 10) == ISOLATE_PROG_INDEX_MASK, "(0xFFFFFFFFu >> 10) == ISOLATE_PROG_INDEX_MASK");
static_assert((0xFFFFFFFFu >> 8) == ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK, "(0xFFFFFFFFu >> 8) == ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK");
static_assert((ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK & MATERIAL_ALPHA_PUNCH_THROUGH_BITFLAG) == 0, "punch-through bit must be above the face culling bits");


struct GLObjectBatchDrawInfo
{
	uint32 program_index_and_flags;
	uint32 material_data_or_mat_index; // If the program draws with GPU-resident material data and bindless textures, this is the material data index.  Otherwise it's the index into ob->materials array.
	uint32 prim_start_offset_B; // Offset in bytes from the start of the index buffer.
	uint32 num_indices;

	inline uint32 getProgramIndex()               const { return program_index_and_flags & ISOLATE_PROG_INDEX_MASK; }
	inline uint32 getProgramIndexAndFaceCulling() const { return program_index_and_flags & ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK; }
	inline bool operator != (const GLObjectBatchDrawInfo& other) const
	{ 
		return 
			program_index_and_flags != other.program_index_and_flags ||
			material_data_or_mat_index != other.material_data_or_mat_index ||
			prim_start_offset_B != other.prim_start_offset_B ||
			num_indices != other.num_indices;
	}
};


struct GLObject
{
	GLObject() noexcept;
	~GLObject();

	GLARE_ALIGNED_16_NEW_DELETE

	// For placement new in PoolAllocator:
#if __cplusplus >= 201703L
		void* operator new  (size_t /*size*/, std::align_val_t /*alignment*/, void* ptr) { return ptr; }
#else
		void* operator new  (size_t /*size*/, void* ptr) { return ptr; }
#endif

	void enableInstancing(VertexBufferAllocator& allocator, const void* instance_matrix_data, size_t instance_matrix_data_size); // Enables instancing attributes, and builds vert_vao.

	void setSingleMaterial(const OpenGLMaterial& mat) { materials.resize(1); materials[0] = mat; }

	ArrayRef<OpenGLBatch> getUsedBatches() const { return use_batches.nonEmpty() ? ArrayRef<OpenGLBatch>(use_batches) : ArrayRef<OpenGLBatch>(mesh_data->batches); }

	Matrix4f ob_to_world_matrix;
	Matrix4f ob_to_world_normal_matrix; // Sign of the determinant * adjugate transpose of upper-left part of ob-to-world matrix.  sign(det(M)) (adj(M)^T)

	// A scaling and translation transformation if position vert attribute coords are uint16.
	Vec4f dequantise_scale; 
	Vec4f dequantise_translation;
	js::AABBox aabb_ws;

	SmallArray<GLObjectBatchDrawInfo, 4> batch_draw_info;

	uint32 vao_and_vbo_key;
	uint32 random_num;

	// Denormalised data
	VAO* vao;
	VBO* vert_vbo;
	VBO* index_vbo;
	uint32 index_type_and_log2_size; // Lower 16 bits are GLenum index_type, upper 16 bits are log_2(size) of index type in bytes (e.g. 0, 1, 2 for 1 B, 2 B, or 4 B)
	GLuint instance_matrix_vbo_name;
	uint32 instance_vbo_stride_B; // Stride of the per-instance data in instance_matrix_vbo.  sizeof(Matrix4f) for ordinary instance matrices (the default), but an object using instance_matrix_vbo for some other kind of per-instance data needs to set this to match.
	uint32 indices_vbo_handle_offset;
	uint32 vbo_handle_base_vertex;
	
	SmallArray<GLObjectBatchDrawInfo, 1> depth_draw_batches; // Index batches, use for depth buffer drawing for shadow mapping.
	// We will use a SmallArray for this with N = 1, since the most likely number of batches is 1.

	// Index batches used when rendering irradiance probe capture cube faces.  Same reasoning for N = 1.  Holds
	// only the materials a capture draws, and always with the face culling bits zeroed - see
	// rebuildObjectProbeCaptureBatches().
	SmallArray<GLObjectBatchDrawInfo, 1> probe_capture_batches;

	Reference<OpenGLMeshRenderData> mesh_data;

	VAORef vert_vao; // Overrides mesh_data->vert_vao if non-null.  Having a vert_vao here allows us to enable instancing, by binding to the instance_matrix_vbo etc..

	//IndexBufAllocationHandle instance_matrix_vbo_handle;
	VBORef instance_matrix_vbo;
	VBORef instance_colour_vbo;
	
	bool always_visible; // For objects like the move/rotate arrows, that should be visible even when behind other objects.
	bool draw_to_mask_map; // Draw to terrain mask map?
	bool draw_snow; // Draw snow on upwards-facing surfaces, if OpenGLScene::draw_snow is also set?  True by default.  Call OpenGLEngine::updateAllMaterialDataOnGPU() after changing it on an object that has been added to the engine.
	int num_instances_to_draw; // e.g. num matrices built in instance_matrix_vbo.
	js::Vector<GlInstanceInfo, 16> instance_info; // Used for updating instance + imposter matrices.
	
	std::vector<OpenGLMaterial> materials;

	// Current animation state:
	int current_anim_i; // Index into animations.
	int next_anim_i;
	double transition_start_time;
	double transition_end_time;
	double use_time_offset;

	float morph_start_dist; // Distance from camera at which we start morphing to the next lower LOD level, for geomorphing objects (terrain).
	float morph_end_dist;

	float depth_draw_depth_bias; // Distance to move fragment position towards sun when drawing to depth buffer.

	float ob_to_world_matrix_determinant;

	js::Vector<GLObjectAnimNodeData, 16> anim_node_data;
	js::Vector<Matrix4f, 16> joint_matrices;

	glare::Array<OpenGLBatch> use_batches; // If non-empty, these batches are used instead of the batches in the mesh data.  See getUsedBatches().

	static const int MAX_NUM_LIGHT_INDICES = 8;
	int light_indices[MAX_NUM_LIGHT_INDICES];

	//glare::PoolAllocator* allocator;
	//int allocation_index;

	int per_ob_vert_data_index;
	int joint_matrices_base_index;
	glare::BestFitAllocator::BlockInfo* joint_matrices_block;

	// From ThreadSafeRefCounted.  Manually define this stuff here, so refcount can be defined not at the start of the structure, which wastes space due to alignment issues.
	inline glare::atomic_int decRefCount() const { return refcount.decrement(); }
	inline void incRefCount() const { refcount.increment(); }
	inline glare::atomic_int getRefCount() const { return refcount; }
	mutable glare::AtomicInt refcount;
};

typedef Reference<GLObject> GLObjectRef;


void doDestroyGLOb(GLObject* ob);

// Template specialisation of destroyAndFreeOb for GLObject.  This is called when being freed by a Reference.
// We will use this to free from the OpenGLEngine PoolAllocator if the object was allocated from there.
template <>
inline void destroyAndFreeOb<GLObject>(GLObject* ob)
{
	doDestroyGLOb(ob);
}




struct GLObjectHash
{
	size_t operator() (const GLObjectRef& ob) const
	{
		return (size_t)ob.getPointer() >> 3; // Assuming 8-byte aligned, get rid of lower zero bits.
	}
};


struct OverlayObject : public ThreadSafeRefCounted
{
	GLARE_ALIGNED_16_NEW_DELETE

	OverlayObject();

	Matrix4f ob_to_world_matrix;

	Reference<OpenGLMeshRenderData> mesh_data;
	
	OpenGLMaterial material;

	Rect2f clip_region; // Region that is not clipped away

	bool draw; // Should this object be drawn (or should it be skipped?).  True by default.
};
typedef Reference<OverlayObject> OverlayObjectRef;


struct OverlayObjectHash
{
	size_t operator() (const OverlayObjectRef& ob) const
	{
		return (size_t)ob.getPointer() >> 3; // Assuming 8-byte aligned, get rid of lower zero bits.
	}
};


class OpenGLEngineSettings
{
public:
	enum ShadowMappingDetail
	{
		ShadowMappingDetail_low, // for mobile
		ShadowMappingDetail_medium, // standard desktop
		ShadowMappingDetail_high, // high-spec desktop
		ShadowMappingDetail_ultra// high-spec desktop
	};


	OpenGLEngineSettings() : enable_debug_output(false), shadow_mapping(false), shadow_mapping_detail(ShadowMappingDetail_medium), static_shadow_maps(true), compress_textures(false), render_to_offscreen_renderbuffers(true), screenspace_refl_and_refr(true), depth_fog(false), render_sun_and_clouds(true), render_water_caustics(true), 
		max_tex_CPU_mem_usage(1024 * 1024 * 1024ull), max_tex_GPU_mem_usage(1024 * 1024 * 1024ull), use_grouped_vbo_allocator(true), msaa_samples(4), allow_bindless_textures(true), 
		allow_multi_draw_indirect(true), use_multiple_phong_uniform_bufs(false), ssao_support(true), ssao(false), irradiance_probes_support(false), volumetric_clouds_support(false) {}

	bool enable_debug_output;
	bool shadow_mapping;
	ShadowMappingDetail shadow_mapping_detail;
	// Create and draw the static (far, 36 m - 1 km) shadow map cascades?  True by default.  When false, only the dynamic cascades are
	// used, so shadows fade out at DEPTH_TEXTURE_SCALE_MULT^2 = 36 m.  Saves two static depth textures (12 MB at ShadowMappingDetail_low).
	// Cannot be toggled at runtime, since it changes how the shaders are compiled.
	bool static_shadow_maps;
	bool compress_textures;
	//bool use_final_image_buffer; // Render to an off-screen buffer, which can be used for post-processing.  Required for bloom post-processing.
	bool render_to_offscreen_renderbuffers;  // Render to an off-screen buffer, which can be used for post-processing.  Required for bloom post-processing and screen-space reflections.
	bool screenspace_refl_and_refr; // Do screenspace reflections and refractions?  Only used for water shader currently.  Requires render_to_offscreen_renderbuffers to be true.
	bool depth_fog;
	bool render_sun_and_clouds;
	bool render_water_caustics;
	bool use_grouped_vbo_allocator; // Use the best-fit allocator to group multiple vertex buffers into one VBO.  Faster rendering but uses more GPU RAM due to unused space in the VBOs.
	int msaa_samples; // MSAA samples, used if use_final_image_buffer is true.  <= 1 to disable MSAA.  For Emscripten/Web platform, only has an effect if render_to_offscreen_renderbuffers is true.

	bool allow_bindless_textures; // Allow use of bindless textures, if supported by the OpenGL implementation?   True by default.
	bool allow_multi_draw_indirect; // Allow multi-draw indirect drawing, if supported by the OpenGL implementation?   True by default.

	uint64 max_tex_CPU_mem_usage; // If total CPU RAM usage of used and cached textures exceeds this value, textures will be removed from cache.  Default: 1GB
	uint64 max_tex_GPU_mem_usage; // If total GPU RAM usage of used and cached textures exceeds this value, textures will be removed from cache.  Default: 1GB

	// For working around a bug on Mac with changing the phong uniform buffer between rendering batches (see https://issues.chromium.org/issues/338348430)
	bool use_multiple_phong_uniform_bufs;

	bool ssao_support; // Should shaders be compiled with SSAO support?
	bool ssao; // Should SSAO be enabled? Can be toggled at runtime.

	// Should the irradiance probe system be built at all?  Off by default while the system is still in development.
	// When off, no probe atlas or capture targets are allocated, the probe programs are not built, and the probe
	// code is compiled out of the material shaders, so the runtime probe flags below have no effect.
	// Cannot be toggled at runtime, since it changes how the shaders are compiled.
	bool irradiance_probes_support;

	// Should the volumetric cloud system be built at all?  Off by default.  When on, the 3D cloud noise volumes
	// are generated at startup (a few hundred ms of CPU work and ~8 MB of GPU memory), the cloud programs are
	// built, and the sky shader hands the cumulus layer over to the cloud pass.  When off, none of that happens
	// and OpenGLScene::draw_volumetric_clouds has no effect.
	// Cannot be toggled at runtime, since it changes how the shaders are compiled.
	bool volumetric_clouds_support;

};


// Should match LightData struct in common_frag_structures.glsl etc.
struct LightGPUData
{
	GLARE_ALIGNED_16_NEW_DELETE

	LightGPUData() : light_type(0), cone_min_cos_angle(0.8f), cone_max_cos_angle(0.85f) {}
	Vec4f pos;
	Vec4f dir;
	Colour4f col;
	int light_type; // 0 = point light, 1 = spotlight
	float cone_min_cos_angle;
	float cone_max_cos_angle; // >= cone_min_cos_angle
};


struct GLLight : public ThreadSafeRefCounted
{
	GLARE_ALIGNED_16_NEW_DELETE

	js::AABBox aabb_ws;
	LightGPUData gpu_data;
	int buffer_index;
	float max_light_dist;
};

typedef Reference<GLLight> GLLightRef;


// Should match FogSettings in fog_frag_shader.glsl
struct FogGPUSettings
{
	float layer_0_A;
	float layer_0_B;
	float layer_1_A;
	float layer_1_B;
};


// Should match CloudSettings in cloud_frag_shader.glsl.  See that file for what the raymarch does with these.
struct CloudGPUSettings
{
	CloudGPUSettings()
	:	bottom_z(1000.f), top_z(2200.f), coverage_bias(0.70f), density(0.05f),
		shape_period(10000.f), detail_period(1200.f), wind_speed(20.f), max_march_dist(40000.f),
		light_march_dist(1200.f), sun_factor(5.f), ambient_factor(1.f), detail_fade_dist(15000.f),
		powder_dist(90.f), ground_albedo(0.06f), shape_vertical_scale(0.35f), padding2(0.f)
	{}

	float bottom_z;			// Altitude of the base of the cloud layer (m).  Matches the flat layer that cloud shadows are cast from.
	float top_z;			// Altitude of the top of the cloud layer (m).
	// Added to weather * 1.6 - 1 before clamping to [0, 1].  Lower for fewer clouds, higher for overcast.
	// Biasing before the clamp preserves clear regions.  Coverage controls the shape threshold and cloud
	// height; density above controls extinction independently, so small clouds can still have dense cores.
	// NOTE: cloud shadows still use the unbiased coverage, so they under-cover the clouds that cast them.
	float coverage_bias;
	float density;			// Extinction coefficient at full density, per metre.

	float shape_period;		// World-space period of the shape noise volume (m).
	float detail_period;	// World-space period of the detail noise volume (m).
	float wind_speed;		// Drift speed of the layer in +x (m/s).  20 matches the drift of cumulusCoverage() in frag_utils.glsl.
	float max_march_dist;	// Cap on the distance marched along the view ray (m).

	float light_march_dist;	// Distance marched towards the sun when computing self-shadowing (m).
	float sun_factor;		// Scales the sunlight contribution.  See the note in cloud_frag_shader.glsl: the few
							// scattering octaves the raymarch can afford don't add up to the brightness of a real
							// cloud, which is lit almost entirely by light that has bounced many times.
	float ambient_factor;	// Scales the sky light contribution.
	float detail_fade_dist;	// Fine erosion fades to an average approximation over the last half of this distance (m).

	float powder_dist;		// Depth scale of the dark-edge (powder) term (m).
	float ground_albedo;	// Fraction of light the ground bounces back up onto the cloud bases.  Raise over snow or sea ice.
	float shape_vertical_scale;	// Vertical period of the shape volume as a fraction of its horizontal period.  Below 1 for cumulus, which are wider than tall.

	// std140 rounds a uniform block's size up to a multiple of 16 bytes, so pad to that here rather than
	// binding a buffer smaller than the block the shader sees.
	float padding2;
};


class TerrainZQueryHandler
{	
public:
	virtual ~TerrainZQueryHandler() {}
	virtual float getMinTerrainZForRegion(float x, float y, float region_w) const = 0;
};


// The OpenGLEngine contains one or more OpenGLScenes.
// An OpenGLScene is a set of objects, plus a camera transform, and associated information.
// The current scene being rendered by the OpenGLEngine can be set with OpenGLEngine::setCurrentScene().
class OpenGLScene : public ThreadSafeRefCounted
{
public:
	GLARE_ALIGNED_16_NEW_DELETE

	OpenGLScene(OpenGLEngine& engine);
	~OpenGLScene();

	friend class OpenGLEngine;

	void setPerspectiveCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float lens_sensor_dist_, float render_aspect_ratio_, float lens_shift_up_distance_,
		float lens_shift_right_distance_, float viewport_aspect_ratio);
	void setOrthoCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float render_aspect_ratio_, float lens_shift_up_distance_,
		float lens_shift_right_distance_, float viewport_aspect_ratio);
	void setDiagonalOrthoCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float render_aspect_ratio_, float viewport_aspect_ratio);
	void setIdentityCameraTransform();

	void calcCamFrustumVerts(float near_dist, float far_dist, Vec4f* verts_out) const;

	void unloadAllData();

	GLMemUsage getTotalMemUsage() const;

	void createSSAOTextures(OpenGLEngine* engine, bool normal_texture_is_uint);
	void buildOutlineTextures(OpenGLEngine* engine);

	Colour3f background_colour;

	bool use_z_up; // Should the +z axis be up (for cameras, sun lighting etc..).  True by default.  If false, y is up.
	// NOTE: Use only with CameraType_Identity currently, clip planes won't be computed properly otherwise.

	bool enable_shadow_mapping; // True by default
	bool draw_water; // True by default
	bool draw_snow; // Draw snow on upwards-facing surfaces of objects with GLObject::draw_snow set?  Can be toggled at runtime.  False by default.
	bool draw_aurora; // False by default

	bool draw_overlay_objects; // Can be toggled at runtime.  True by default.

	// If true, the scene is rendered to an offscreen and internally allocated framebuffer.  This allows for bloom effects etc.
	// If false, the scene is rendered directly to the framebuffer set by setTargetFrameBuffer().
	bool render_to_main_render_framebuffer; // True by default

	bool collect_stats; // Typically we are only interested in render stats for the main scene.

	bool cloud_shadows; // True by default

	// Raymarch volumetric cumulus?  True by default, but only has an effect if
	// OpenGLEngineSettings::volumetric_clouds_support is set.
	bool draw_volumetric_clouds;

	float bloom_strength; // [0-1].  Strength 0 turns off bloom.  0 by default.

	float wind_strength; // Default = 1.

	float water_level_z; // Default = 0.  Controls drawing of underwater caustics.

	float water_turbidity; // [0, 1].  0 = clear ocean, 1 = coastal.  Default = 0.2.

	float dof_blur_strength; // Default = 0.
	float dof_blur_focus_distance; // Default = 1.

	FogGPUSettings fog_settings;

	CloudGPUSettings cloud_settings;

	float exposure_factor; // Default = 1

	float saturation_multiplier; // Default = 1

	js::Vector<Vec4f, 16> blob_shadow_locations;
	Vec4f grass_pusher_sphere_pos;
public:
	float use_sensor_width;
	float use_sensor_height;
	float lens_sensor_dist;
	float render_aspect_ratio;
	float lens_shift_up_distance;
	float lens_shift_right_distance;
private:
	// These enum values should match the defines in common_frag_structures.glsl
	enum CameraType
	{
		CameraType_Identity = 0, // Identity camera transform.
		CameraType_Perspective = 1,
		CameraType_Orthographic = 2,
		CameraType_DiagonalOrthographic = 3
	};

	CameraType camera_type;

	Matrix4f world_to_camera_space_matrix; // Maps world space to a camera space where (1,0,0) is right, (0,1,0) is forwards and (0,0,1) is up.
public:
	Matrix4f cam_to_world;
	Matrix4f overlay_world_to_camera_space_matrix; // Identity by default

	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> objects;
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> animated_objects; // Objects for which we need to update the animation data (bone matrices etc.) every frame.
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> transparent_objects;
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> alpha_blended_objects;
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> alpha_punch_through_objects; // For WebGL, objects that write alpha zero to punch wholes in the canvas to show video elements below.
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> splat_cloud_objects; // Gaussian splat clouds, drawn in their own pass before the alpha-blended objects.
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> water_objects;
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> decal_objects;
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> mask_map_objects; // Objects with draw_to_mask_map set.  draw_to_mask_map needs to be set before the object is added.
	glare::LinearIterSet<Reference<GLObject>, GLObjectHash> always_visible_objects; // For objects like the move/rotate arrows, that should be visible even when behind other objects.
	glare::LinearIterSet<Reference<OverlayObject>, OverlayObjectHash> overlay_objects; // UI overlays
	std::set<Reference<GLObject>> materialise_objects; // Objects currently playing materialise effect


	std::vector<Reference<FrameBuffer> > downsize_framebuffers;
	std::vector<Reference<OpenGLTexture> > downsize_target_textures;

	std::vector<Reference<FrameBuffer> > blur_framebuffers_x; // Blurred in x direction
	std::vector<Reference<OpenGLTexture> > blur_target_textures_x;

	std::vector<Reference<FrameBuffer> > blur_framebuffers; // Blurred in both directions:
	std::vector<Reference<OpenGLTexture> > blur_target_textures;

	Reference<FrameBuffer> main_render_framebuffer;
	Reference<FrameBuffer> main_render_copy_framebuffer;

	Reference<RenderBuffer> main_colour_renderbuffer;
	Reference<RenderBuffer> main_normal_renderbuffer;
	Reference<RenderBuffer> main_depth_renderbuffer;
	Reference<RenderBuffer> transparent_accum_renderbuffer;
	Reference<RenderBuffer> total_transmittance_renderbuffer;

	OpenGLTextureRef main_colour_copy_texture;
	OpenGLTextureRef main_depth_copy_texture;
	OpenGLTextureRef main_normal_copy_texture;
	OpenGLTextureRef transparent_accum_copy_texture;
	OpenGLTextureRef total_transmittance_copy_texture;

	// Gaussian splat clouds blend into a buffer of their own, which is then resolved onto the main colour buffer - see
	// OpenGLEngine::drawSplatClouds().  Allocated there on demand, so a scene with no splat clouds doesn't pay for it.
	Reference<RenderBuffer> splat_accum_renderbuffer;
	OpenGLTextureRef splat_accum_copy_texture;


	Reference<FrameBuffer> pre_dof_framebuffer;
	OpenGLTextureRef pre_dof_colour_texture;

	Reference<FrameBuffer> post_dof_framebuffer;
	OpenGLTextureRef post_dof_colour_texture;


	// Prepass will render to the multisampled prepass_msaa_framebuffer, which is then resolved to prepass_framebuffer: prepass_colour_texture, prepass_normal_texture, prepass_depth_texture.
	// Then SSAO is computed, reading from prepass_framebuffer.
	// Multisampling means that thin geometry (thinner than a pre-pass pixel), which only covers some of the samples in a pixel, isn't lost.
	Reference<FrameBuffer> prepass_msaa_framebuffer;
	OpenGLTextureRef prepass_msaa_colour_texture;
	OpenGLTextureRef prepass_msaa_normal_texture;
	OpenGLTextureRef prepass_msaa_depth_texture;

	Reference<FrameBuffer> prepass_framebuffer;
	OpenGLTextureRef prepass_colour_texture;
	OpenGLTextureRef prepass_normal_texture;
	OpenGLTextureRef prepass_depth_texture;

	Reference<FrameBuffer> compute_ssao_framebuffer;
	OpenGLTextureRef ssao_texture;
	OpenGLTextureRef ssao_specular_texture;
	OpenGLTextureRef ssao_depth_normal_texture; // Written by the compute SSAO pass: xyz = cam space normal, w = linear depth (or -1 where nothing was drawn).  Read by the blur passes, so they don't have to fetch and decode the prepass depth and normal for each tap.

	OpenGLTextureRef blurred_ssao_texture;
	OpenGLTextureRef blurred_ssao_texture_x;
	OpenGLTextureRef blurred_ssao_specular_texture; // rgb = SSR hit radiance * coverage, w = hit coverage.
	Reference<FrameBuffer> blurred_ssao_framebuffer; // Blurred in both directions:
	Reference<FrameBuffer> blurred_ssao_framebuffer_x; // blurred in x direction
	Reference<FrameBuffer> blurred_ssao_specular_framebuffer; // Blurred in both directions:

	UniqueRef<SSRBlurPyramidTextures> ssr_blur_pyramid_textures; // For blurring ssao_specular_texture into blurred_ssao_specular_texture.

	Reference<FrameBuffer> fog_framebuffer;
	OpenGLTextureRef fog_colour_texture;

	// The volumetric cloud raymarch runs at half resolution into cloud_texture (rgb = in-scattered radiance,
	// a = transmittance), which is then upsampled and blended into main_render_framebuffer.  See doVolumetricCloudPass().
	// Only allocated when OpenGLEngineSettings::volumetric_clouds_support is set.
	Reference<FrameBuffer> cloud_framebuffer;
	OpenGLTextureRef cloud_texture;


	Reference<FrameBuffer> outline_solid_framebuffer;
	Reference<FrameBuffer> outline_edge_framebuffer;
	Reference<OpenGLTexture> outline_solid_tex;
	Reference<OpenGLTexture> outline_edge_tex;


	Reference<ShadowMapping> shadow_mapping;
	uint64 shadow_mapping_frame_num;


	Vec4f sun_dir; // Dir to sun.
	Vec4f sun_dir_cam_space;
	Vec4f sun_spec_rad_times_solid_angle;
	Vec4f sky_av_spec_rad;
	Vec4f sun_and_sky_av_spec_rad;
	Vec4f air_scattering_coeffs;
	float sun_phi;

	bool loaded_maps_for_sun_dir;

	int viewport_w, viewport_h;

	GLObjectRef env_ob;

	std::set<Reference<GLLight>> lights;

	HashedGrid2<GLLight*, std::hash<GLLight*>> light_grid;

	TerrainZQueryHandler* terrain_z_query_handler; // Used for doing getMinTerrainZForRegion queries for shadow mapping.

private:
	float max_draw_dist;
	float near_draw_dist;
public:
	Planef frustum_clip_planes[6];
	int num_frustum_clip_planes; // <= 6
	js::AABBox frustum_aabb;

	Matrix4f last_view_matrix;

	uint64 frame_num;
};


typedef Reference<OpenGLScene> OpenGLSceneRef;


struct OpenGLSceneHash
{
	size_t operator() (const OpenGLSceneRef& scene) const
	{
		return (size_t)scene.getPointer() >> 3; // Assuming 8-byte aligned, get rid of lower zero bits.
	}
};


struct FrameBufTextures
{
	Reference<OpenGLTexture> colour_texture;
	Reference<OpenGLTexture> emission_texture;
	Reference<OpenGLTexture> depth_texture;
};


/*
We will pack various IDs for each batch to draw together into a 32-bit uint, then radix sort the uints.
We will allocate a certain number of bits to each type of ID.
The more expensive the state change, the more significant bit position we allocate the IDs.
Index type is in here so we can group together more calls for multi-draw-indirect.
If the actual ID exceeds the allocated number of bits, rendering will still be correct, we just will do more state changes than strictly needed.

             bits allocated    bit index (0 = least significant bit)
alpha test:        1 bit       31
program_index:     8 bits      23
face_culling:      2 bits      21
VAO id:	           9 bits      12
vert VBO id:       5 bits      7
index VBO id:      5 bits      2
index type bits:   2 bits      0
*/

#define BATCHDRAWINFO_ALPHA_TEST_BIT_INDEX     31
#define BATCHDRAWINFO_PROGRAM_INDEX_BIT_INDEX  23
#define BATCHDRAWINFO_FACE_CULLING_BIT_INDEX   21
#define BATCHDRAWINFO_VAO_ID_BIT_INDEX         12
#define BATCHDRAWINFO_VERT_VBO_ID_BIT_INDEX    7
#define BATCHDRAWINFO_INDEX_VBO_ID_BIT_INDEX   2

// Make the VAO id, vert VBO id, index VBO id, and index type bits part of the key (lower 4 fields)
inline uint32 makeVAOAndVBOKey(uint32 vao_id, uint32 vert_vbo_id, uint32 idx_vbo_id, uint32 index_type_bits)
{
	return ((vao_id & 511u) << BATCHDRAWINFO_VAO_ID_BIT_INDEX) | ((vert_vbo_id & 31u) << BATCHDRAWINFO_VERT_VBO_ID_BIT_INDEX) | ((idx_vbo_id & 31u) << BATCHDRAWINFO_INDEX_VBO_ID_BIT_INDEX) | index_type_bits;
}

struct BatchDrawInfo
{
	// To form key:
	// prog_index_and_face_culling_bits is laid out as documented in 'program_index_and_flags' section above.
	// Get lower 8 buts of program index (which is at bit 0), shift left to bit position 23 (BATCHDRAWINFO_PROGRAM_INDEX_BIT_INDEX).
	// Get 2 face culling bits (which are at bits 23 and 24 (ISOLATE_FACE_CULLING_MASK)), shift right from bit 23 to 21.

	BatchDrawInfo() {}
	BatchDrawInfo(uint32 prog_index_and_face_culling_bits, uint32 vao_and_vbo_key, const GLObject* ob_, uint32 batch_i_) 
	:	key(((prog_index_and_face_culling_bits & 255u) << BATCHDRAWINFO_PROGRAM_INDEX_BIT_INDEX) | ((prog_index_and_face_culling_bits & ISOLATE_FACE_CULLING_MASK) >> (MATERIAL_FACE_CULLING_BIT_INDEX - BATCHDRAWINFO_FACE_CULLING_BIT_INDEX)) | vao_and_vbo_key),
		batch_i(batch_i_), ob(ob_)
	{}

	BatchDrawInfo(uint32 prog_index_and_face_culling_bits, uint32 vao_id, uint32 vert_vbo_id, uint32 idx_vbo_id, uint32 index_type_bits, const GLObject* ob_, uint32 batch_i_) 
	:	key(((prog_index_and_face_culling_bits & 255u) << BATCHDRAWINFO_PROGRAM_INDEX_BIT_INDEX) | ((prog_index_and_face_culling_bits & ISOLATE_FACE_CULLING_MASK) >> (MATERIAL_FACE_CULLING_BIT_INDEX - BATCHDRAWINFO_FACE_CULLING_BIT_INDEX)) | makeVAOAndVBOKey(vao_id, vert_vbo_id, idx_vbo_id, index_type_bits)),
		batch_i(batch_i_), ob(ob_)
	{
		assert(index_type_bits <= 2);
	}
	std::string keyDescription() const;

	uint32 key; // for sorting
	uint32 batch_i;
	const GLObject* ob;
	
	/*bool operator < (const BatchDrawInfo& other) const
	{
		if(key < other.key)
			return true;
		else if(key > other.key)
			return false;
		else
			return ob->mesh_data.ptr() < other.ob->mesh_data.ptr();
	}*/
};

// Similar to BatchDrawInfo, but with a distance field, so we can sort from far to near.
// Also has no batch_i as we will assume we are always drawing batch 0.
struct BatchDrawInfoWithDist
{
	BatchDrawInfoWithDist() {}
	BatchDrawInfoWithDist(uint32 prog_index_and_face_culling_bits, uint32 vao_and_vbo_key, uint32 dist_, const GLObject* ob_)
	:	prog_vao_key(((prog_index_and_face_culling_bits & 255u) << BATCHDRAWINFO_PROGRAM_INDEX_BIT_INDEX) | ((prog_index_and_face_culling_bits & ISOLATE_FACE_CULLING_MASK) >> (MATERIAL_FACE_CULLING_BIT_INDEX - BATCHDRAWINFO_FACE_CULLING_BIT_INDEX)) | vao_and_vbo_key),
		dist(dist_),
		ob(ob_)
	{}

	uint32 prog_vao_key;
	uint32 dist;
	const GLObject* ob;
};


// One [begin, end) sub-range of the splat cloud working array still to be ordered - see orderSplatCloudsBackToFront().
struct SplatCloudRange
{
	SplatCloudRange() {}
	SplatCloudRange(uint32 begin_, uint32 end_) : begin(begin_), end(end_) {}

	uint32 begin;
	uint32 end;
};


// Permutes clouds[0, num_clouds) into the order they have to be drawn in, farthest first.  The clouds' AABBs must be
// pairwise disjoint, which GaussianSplatRenderer guarantees by merging any that aren't.  range_stack is working space.
// Used by OpenGLEngine::drawSplatClouds(); declared here so OpenGLEngineTests can reach it.
void orderSplatCloudsBackToFront(const GLObject** clouds, size_t num_clouds, const Vec4f& campos_ws, js::Vector<SplatCloudRange, 16>& range_stack);



// Matches MaterialData defined in common_frag_structures.glsl
// Used for transparent mats also.
struct PhongUniforms
{
	Colour4f diffuse_colour; // linear sRGB.  // Alpha is stored in diffuse_colour.w
	Colour3f transmission_colour; // linear sRGB
	Colour3f emission_colour; // linear sRGB, spectral radiance * 1.0e-9
	Vec2f texture_upper_left_matrix_col0;
	Vec2f texture_upper_left_matrix_col1;
	Vec2f texture_matrix_translation;

	uint64 diffuse_tex; // Bindless texture handle
	uint64 metallic_roughness_tex; // Bindless texture handle
	uint64 lightmap_tex; // Bindless texture handle
	uint64 emission_tex; // Bindless texture handle
	uint64 backface_albedo_tex; // Bindless texture handle
	uint64 transmission_tex; // Bindless texture handle
	uint64 normal_map; // Bindless texture handle
	uint64 combined_array_tex; // Bindless texture handle

	int flags;
	float roughness;
	float fresnel_scale;
	float metallic_frac;
	float begin_fade_out_distance;
	float end_fade_out_distance;

	float materialise_lower_z;
	float materialise_upper_z;
	float materialise_start_time;

	float dopacity_dt; // dopacity/dt
	float padding_b0;
	float padding_b1;
};


// Should be the same layout as in common_frag_structures.glsl
struct MaterialCommonUniforms
{
	Matrix4f frag_view_matrix; // world space to camera space matrix
	Vec4f sundir_cs;
	Vec4f sundir_ws;
	Vec4f sun_spec_rad_times_solid_angle; // spectral rad * 1.0e-9 * solid angle
	Vec4f sky_av_spec_rad;         // spectral rad * 1.0e-9
	Vec4f sun_and_sky_av_spec_rad; // spectral rad * 1.0e-9
	Vec4f air_scattering_coeffs;
	Vec4f mat_common_campos_ws;
	float near_clip_dist;
	float far_clip_dist;
	float time;
	float l_over_w; // lens_sensor_dist / sensor width
	float l_over_h; // lens_sensor_dist / sensor height
	float env_phi;
	float water_level_z;
	int camera_type; // OpenGLScene::CameraType

	int mat_common_flags;
	float cloud_layer_mid_z; // Altitude the cloud env map is parallax-corrected against.  See sampleCloudEnvMapWithParallax().
	float w_over_l; // 1 / l_over_w, so shaders can multiply instead of divide
	float h_over_l; // 1 / l_over_h

	Matrix4f frag_shadow_texture_matrix[ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES + ShadowMapping::NUM_STATIC_DEPTH_TEXTURES];

	Vec4f probe_grid_origin; // xyz = world space position of grid probe (0, 0, 0).  w = probe spacing.
	int probe_grid_dims[4];  // xyz = number of probes along each axis.  w = atlas index of grid probe (0, 0, 0).

	// See ShadowMapping::dynamic_cascade_bias_scale.  Only the first NUM_DYNAMIC_DEPTH_TEXTURES and
	// NUM_STATIC_DEPTH_TEXTURES components respectively are used.
	Vec4f dynamic_cascade_bias_scales;
	Vec4f static_cascade_bias_scales;

	// Basis of the plane normal to the sun direction that the underwater caustics are projected onto.
	Vec4f caustic_right_ws;
	Vec4f caustic_up_ws;

	// Water absorption, scattering and extinction coefficients, per metre, for the scene's water_turbidity.  See setWaterUniforms().
	Vec4f water_sigma_a;
	Vec4f water_sigma_s;
	Vec4f water_sigma_t; // w = distance through the water past which the scene behind is attenuated to nothing.
};


// Matches DepthUniforms defined in depth_frag_shader.glsl
SSE_CLASS_ALIGN DepthUniforms
{
public:
	Vec2f texture_upper_left_matrix_col0;
	Vec2f texture_upper_left_matrix_col1;
	Vec2f texture_matrix_translation;

	uint64 diffuse_tex; // Bindless texture handle

	int flags;
	float begin_fade_out_distance;
	float end_fade_out_distance;

	float materialise_lower_z;
	float materialise_upper_z;
	float materialise_start_time;
	
	float padding_d0;
	float padding_d1;
};


// Should be the same layout as in common_vert_structures.glsl
struct SharedVertUniforms
{
	Matrix4f proj_matrix; // same for all objects
	Matrix4f view_matrix; // same for all objects
	
	Vec4f campos_ws; // same for all objects
	Vec4f vert_sundir_ws;
	Vec4f grass_pusher_sphere_pos;

	float vert_uniforms_time;
	float wind_strength;

	float padding_0; // AMD drivers have different opinions on if structures are padded than Nvidia drivers, so explicitly pad.
	float padding_1;
};


// Should be the same layout as PerObjectVertUniformsStruct in common_vert_structures.glsl
struct PerObjectVertUniforms
{
	Matrix4f model_matrix; // ob_to_world_matrix
	Matrix4f normal_matrix; // ob_to_world_inv_transpose_matrix

	Vec4f dequantise_scale;
	Vec4f dequantise_translation;

	int light_indices[8];

	float depth_draw_depth_bias;
	float model_matrix_upper_left_det;

	float uv0_scale;
	float uv1_scale;
};

// Should be the same layout as ObJointAndMatIndicesStruct in common_vert_structures.glsl
struct ObJointAndMatIndicesStruct
{
	int per_ob_data_index;
	int joints_base_index;
	int material_index;
	int padding;
};


// See https://www.khronos.org/registry/OpenGL-Refpages/gl4/html/glMultiDrawElementsIndirect.xhtml
struct DrawElementsIndirectCommand
{
	uint32 count;
	uint32 instanceCount;
	uint32 firstIndex;
	uint32 baseVertex;
	uint32 baseInstance;
};


struct MeshDataLoadingProgress
{
	MeshDataLoadingProgress() : vert_total_size_B(0), vert_next_i(0), index_total_size_B(0), index_next_i(0) {}

	bool done() const { return vert_next_i >= vert_total_size_B && index_next_i >= index_total_size_B; }

	std::string summaryString() const;

	size_t vert_total_size_B;
	size_t vert_next_i;
	size_t index_total_size_B;
	size_t index_next_i;
};


struct ReloadShadersCallback
{
	virtual void reloadShaders() = 0;
};


class OpenGLEngine final : public ThreadSafeRefCounted, public AsyncTextureLoadedHandler
{
public:
	GLARE_ALIGNED_16_NEW_DELETE

	OpenGLEngine(const OpenGLEngineSettings& settings);
	~OpenGLEngine();

	friend class TextureLoading;
	friend class TerrainSystem;

	//---------------------------- Initialisation/deinitialisation --------------------------
	// data_dir should contain 'gl_data' and 'shaders' dirs.
	void initialise(const std::string& data_dir, Reference<TextureServer> texture_server, PrintOutput* print_output, glare::TaskManager* main_task_manager, glare::TaskManager* high_priority_task_manager,
		Reference<glare::Allocator> mem_allocator); // data_dir should have 'shaders' and 'gl_data' in it.  texture_server can be NULL.
	bool initSucceeded() const { return init_succeeded; }
	std::string getInitialisationErrorMsg() const { return initialisation_error_msg; }

	void startAsyncLoadingData(AsyncTextureLoader* async_texture_loader);
	virtual void textureLoaded(Reference<OpenGLTexture> texture, const std::string& local_filename) override;

	void unloadAllData();

	const std::string& getPreprocessorDefines() const { return preprocessor_defines; } // for compiling shader programs
	const std::string& getPreprocessorDefinesWithCommonVertStructs() const { return preprocessor_defines_with_common_vert_structs; } // for compiling shader programs
	const std::string& getPreprocessorDefinesWithCommonFragStructs() const { return preprocessor_defines_with_common_frag_structs; } // for compiling shader programs
	const std::string& getVersionDirective() const { return version_directive; } // for compiling shader programs

	const std::string& getDataDir() const { return data_dir; } // data_dir should contain 'gl_data' and 'shaders' dirs.
	const std::string& getShadersDir() const { return shaders_dir; }

	void waitForAllBuildingProgramsToBuild();

	void setReloadShadersCallback(ReloadShadersCallback* new_callback) { reload_shaders_callback = new_callback; }

	void bindCommonVertUniformBlocksToProgram(const Reference<OpenGLProgram>& prog);
	//----------------------------------------------------------------------------------------


	//---------------------------- Adding and removing objects -------------------------------

	Reference<GLObject> allocateObject();

	// Add object to world.  Doesn't load textures for object.
	void addObject(const Reference<GLObject>& object);
	//void addObjectAndLoadTexturesImmediately(const Reference<GLObject>& object);
	void removeObject(const Reference<GLObject>& object);
	bool isObjectAdded(const Reference<GLObject>& object) const;

	// Overlay objects are considered to be in default (z -1 to 1) OpenGL clip-space coordinates.  (See https://www.songho.ca/opengl/gl_projectionmatrix.html)
	// The x axis is to the right, y up, and positive z away from the camera into the scene.
	// x=-1 is the left edge of the viewport, x=+1 is the right edge.
	// y=-1 is the bottom edge of the viewport, y=+1 is the top edge.
	// z=-1 is the near clip plane, z=1 is the far clip plane
	//
	// Overlay objects are drawn back-to-front, without z-testing, using the overlay shaders.
	void addOverlayObject(const Reference<OverlayObject>& object);
	void removeOverlayObject(const Reference<OverlayObject>& object);
	//----------------------------------------------------------------------------------------


	//---------------------------- Lights ----------------------------------------------------
	void addLight(GLLightRef light);
	void removeLight(GLLightRef light);
	void lightUpdated(GLLightRef light);
	void setLightPos(GLLightRef light, const Vec4f& new_pos);
	//----------------------------------------------------------------------------------------

	//---------------------------- Updating objects ------------------------------------------
	void updateObjectTransformData(GLObject& object); // Updates object ob_to_world_inv_transpose_matrix and aabb_ws, then updates object data on GPU.
	void objectTransformDataChanged(GLObject& object); // Just update object data on GPU.
	const js::AABBox getAABBWSForObjectWithTransform(GLObject& object, const Matrix4f& to_world);

	void newMaterialUsed(OpenGLMaterial& mat, bool use_vert_colours, bool uses_instancing, bool uses_skinning, bool use_vert_tangents, bool position_w_is_oct16_normal);
	void objectMaterialsUpdated(GLObject& object);
	void updateAllMaterialDataOnGPU(GLObject& object); // Don't reassign shaders, just upload material data to GPU for each material
	void materialTextureChanged(GLObject& object, OpenGLMaterial& mat);  // Update material data on GPU

	void objectBatchDataChanged(GLObject& object);
	//----------------------------------------------------------------------------------------


	//---------------------------- Object selection ------------------------------------------
	void selectObject(const Reference<GLObject>& object);
	void deselectObject(const Reference<GLObject>& object);
	void deselectAllObjects();
	void setSelectionOutlineColour(const Colour4f& col);
	void setSelectionOutlineWidth(float line_width_px);
	//----------------------------------------------------------------------------------------


	//---------------------------- Object queries --------------------------------------------
	bool isObjectInCameraFrustum(const GLObject& object);
	//----------------------------------------------------------------------------------------


	//---------------------------- Camera queries --------------------------------------------
	Vec4f getCameraPositionWS() const;

	// Return window coordinates - e.g. coordinates in the viewport, for a given world space position.  (0,0) is the top left of the viewport.
	bool getWindowCoordsForWSPos(const Vec4f& pos_ws, Vec2f& coords_out) const; // Returns true if in front of camera

	Vec4f pixelToRayDirWS(const Vec2f& px) const;

	// Returns true if world space position is on front side of camera.
	bool worldSpacePosToPixel(const Vec4f& ws_pos, Vec2f& px_out);
	//----------------------------------------------------------------------------------------


	//---------------------------- Texture loading -------------------------------------------
	// Return an OpenGL texture based on tex_path.  Loads it from disk if needed.  Blocking.
	// Throws glare::Exception if texture could not be loaded.
	Reference<OpenGLTexture> getTexture(const std::string& tex_path, const TextureParams& params = TextureParams());

	// If the texture identified by key has been loaded into OpenGL, then return the OpenGL texture.
	// If the texture is not loaded, return a null reference.
	Reference<OpenGLTexture> getTextureIfLoaded(const OpenGLTextureKey& key);

	Reference<OpenGLTexture> loadCubeMap(const std::vector<Reference<Map2D> >& face_maps, const TextureParams& params = TextureParams());

	// If the texture identified by key has been loaded into OpenGL, then return the OpenGL texture.
	// Otherwise load the texture from map2d into OpenGL immediately.
	Reference<OpenGLTexture> getOrLoadOpenGLTextureForMap2D(const OpenGLTextureKey& key, const Map2D& map2d, const TextureParams& params = TextureParams());

	void addOpenGLTexture(const OpenGLTextureKey& key, const Reference<OpenGLTexture>& tex); // Adds to opengl_textures.  Assigns texture to all inserted objects that are using it according to opengl_mat.tex_path.

	void removeOpenGLTexture(const OpenGLTextureKey& key); // Erases from opengl_textures.

	bool isOpenGLTextureInsertedForKey(const OpenGLTextureKey& key) const;

	Reference<TextureServer>& getTextureServer() { return texture_server; } // May be NULL

	bool DXTTextureCompressionSupportedAndEnabled() const { return texture_compression_s3tc_support && settings.compress_textures; }

	TextureAllocator& getTextureAllocator() { return texture_allocator; }
	//------------------------------- End texture loading ------------------------------------

	//---------------------------- Built-in texture access -------------------------------------------
	OpenGLTexture& getFBMTex() const { return *fbm_tex; }
	//----------------------------------------------------------------------------------------


	//------------------------------- Camera management --------------------------------------
	void setPerspectiveCameraTransform(const Matrix4f& world_to_camera_space_matrix, float sensor_width, float lens_sensor_dist, float render_aspect_ratio, float lens_shift_up_distance,
		float lens_shift_right_distance);

	// If world_to_camera_space_matrix is the identity, results in a camera, with forwards = +y, right = +x, up = +z. 
	// Left clip plane will be at camera position x - sensor_width/2, right clip plane at camera position x + sensor_width/2
	// Cam space width = sensor_width.
	void setOrthoCameraTransform(const Matrix4f& world_to_camera_space_matrix, float sensor_width, float render_aspect_ratio, float lens_shift_up_distance,
		float lens_shift_right_distance);

	void setDiagonalOrthoCameraTransform(const Matrix4f& world_to_camera_space_matrix, float sensor_width, float render_aspect_ratio);

	void setIdentityCameraTransform(); // See also use_z_up to use z-up like opengl.
	//----------------------------------------------------------------------------------------


	//------------------------------- Environment material/map management --------------------
	void setSunDir(const Vec4f& d); // Set direction to sun.
	const Vec4f getSunDir() const;

	void setEnvMapTransform(const Matrix3f& transform);

	void setEnvMat(const OpenGLMaterial& env_mat);
	const OpenGLMaterial& getEnvMat() const { return current_scene->env_ob->materials[0]; }

	void setCirrusTexture(const Reference<OpenGLTexture>& tex);

	//void setSnowIceTexture(const Reference<OpenGLTexture>& tex) { this->snow_ice_normal_map = tex; } // Snow is only drawn if this is set.
	void setSnowTrackTexture(const Reference<OpenGLTexture>& tex) { this->snow_track_tex = tex; } // Map of how far the snow has been pressed down.  May be null.  See snowTrackFrac() in phong_frag_shader.glsl.
	bool isSnowDrawnInScene(const OpenGLScene& scene) const { return scene.draw_snow; }
	//----------------------------------------------------------------------------------------

	//------------------------------- Terrain --------------------
	void setDetailTexture(int index, const OpenGLTextureRef& tex);
	void setDetailHeightmap(int index, const OpenGLTextureRef& tex);
	void setDetailNormalMap(int index, const OpenGLTextureRef& tex); // Only index 3 (beach sand) is currently used.
	OpenGLTextureRef getDetailTexture(int index) const;
	OpenGLTextureRef getDetailHeightmap(int index) const;
	//----------------------------------------------------------------------------------------


	//--------------------------------------- Drawing ----------------------------------------
	void setDrawWireFrames(bool draw_wireframes_) { draw_wireframes = draw_wireframes_; }
	void setMaxDrawDistance(float d) { current_scene->max_draw_dist = d; } // Set far draw distance
	void setNearDrawDistance(float d) { current_scene->near_draw_dist = d; } // Set near draw distance
	void setCurrentTime(float time);
	float getCurrentTime() const { return current_time; }

	void draw();
	//----------------------------------------------------------------------------------------


	//--------------------------------------- Viewport ----------------------------------------
	// Applies to current scene
	void setViewportDims(int viewport_w_, int viewport_h_);
	void setViewportDims(const Vec2i& viewport_dims) { setViewportDims(viewport_dims.x, viewport_dims.y); }
	Vec2i getViewportDims() const { return Vec2i(current_scene->viewport_w, current_scene->viewport_h); }
	int getViewPortWidth()  const { return current_scene->viewport_w; } // Return viewport width, in pixels.
	int getViewPortHeight() const { return current_scene->viewport_h; }
	float getViewPortAspectRatio() const { return (float)getViewPortWidth() / (float)(getViewPortHeight()); } // Viewport width / viewport height.
	//----------------------------------------------------------------------------------------


	//----------------------------------- Mesh functions -------------------------------------
	Reference<OpenGLMeshRenderData> getLineMeshData(); // A line from (0, 0, 0) to (1, 0, 0)
	Reference<OpenGLMeshRenderData> getSphereMeshData();
	Reference<OpenGLMeshRenderData> getCubeMeshData(); // Bottom left corner will be at origin, opposite corner will lie at (1, 1, 1)
	Reference<OpenGLMeshRenderData> getUnitQuadMeshData(); // A quad from (0, 0, 0) to (1, 1, 0)
	Reference<OpenGLMeshRenderData> getCylinderMesh(); // A cylinder from (0,0,0), to (0,0,1) with radius 1;
	Reference<OpenGLMeshRenderData> getSpriteQuadMeshData() { return sprite_quad_meshdata; }

	GLObjectRef makeAABBObject(const Vec4f& min_, const Vec4f& max_, const Colour4f& col);
	GLObjectRef makeCuboidEdgeAABBObject(const Vec4f& min_, const Vec4f& max_, const Colour4f& col, float edge_width_scale = 0.1f);
	GLObjectRef makeArrowObject(const Vec4f& startpos, const Vec4f& endpos, const Colour4f& col, float radius_scale);
	GLObjectRef makeSphereObject(float radius, const Colour4f& col);
	GLObjectRef makeCylinderObject(float radius, const Colour4f& col); // A cylinder from (0,0,0), to (0,0,1) with radius 1;

	static Matrix4f AABBObjectTransform(const Vec4f& min_os, const Vec4f& max_os);
	static Matrix4f arrowObjectTransform(const Vec4f& startpos, const Vec4f& endpos, float radius_scale);
	

	static Reference<OpenGLMeshRenderData> buildMeshRenderData(VertexBufferAllocator& allocator, const js::Vector<Vec3f, 16>& vertices, const js::Vector<Vec3f, 16>& normals, const js::Vector<Vec2f, 16>& uvs, const js::Vector<uint32, 16>& indices);

	static void initialiseMeshDataLoadingProgress(OpenGLMeshRenderData& data, MeshDataLoadingProgress& loading_progress);
	static void partialLoadOpenGLMeshDataIntoOpenGL(VertexBufferAllocator& allocator, OpenGLMeshRenderData& data, MeshDataLoadingProgress& loading_progress, size_t& total_bytes_uploaded_in_out, size_t max_total_upload_bytes);

	static void loadOpenGLMeshDataIntoOpenGL(VertexBufferAllocator& allocator, OpenGLMeshRenderData& data);
	//---------------------------- End mesh functions ----------------------------------------


	//----------------------------------- Readback -------------------------------------------
	float getPixelDepth(int pixel_x, int pixel_y);

	Reference<ImageMap<uint8, UInt8ComponentValueTraits> > getRenderedColourBuffer(size_t xres, size_t yres, bool buffer_has_alpha);

	// Creates some off-screen render buffers, sets as target_frame_buffer, draws the current scene.
	// Then captures the draw result using glReadPixels() in getRenderedColourBuffer() and returns as an ImageMapUInt8.
	Reference<ImageMap<uint8, UInt8ComponentValueTraits> > drawToBufferAndReturnImageMap();

	// Makes the next draw() call start an async grab of the rendered frame with grabber, scaled to dest_w x dest_h, e.g. for video recording.
	// The grab is done before UI overlay objects are drawn, so they aren't included.  grabber must stay alive until the next draw() call.
	void requestFrameGrab(AsyncFrameGrabber* grabber, int dest_w, int dest_h, double frame_time);
	//----------------------------------------------------------------------------------------


	//----------------------------------- Target framebuffer ---------------------------------
	// Set the primary render target frame buffer.  Can be NULL in which case framebuffer 0 is drawn to.
	void setTargetFrameBuffer(const Reference<FrameBuffer> frame_buffer) { target_frame_buffer = frame_buffer; }
	void setTargetFrameBufferAndViewport(const Reference<FrameBuffer> frame_buffer); // Set target framebuffer, also set viewport to the whole framebuffer.

	Reference<FrameBuffer> getTargetFrameBuffer() const { return target_frame_buffer; }

	void setReadFrameBufferToDefault();
	//----------------------------------------------------------------------------------------
	

	//----------------------------------- Scene management -----------------------------------
	void addScene(const Reference<OpenGLScene>& scene);
	void removeScene(const Reference<OpenGLScene>& scene);
	void setCurrentScene(const Reference<OpenGLScene>& scene);
	OpenGLScene* getCurrentScene() { return current_scene.ptr(); }
	//----------------------------------------------------------------------------------------


	//----------------------------------- Diagnostics ----------------------------------------
	GLMemUsage getTotalMemUsage() const;

	std::string getDiagnostics() const;
	std::string getTopTexturesDiagnostics(size_t max_num_textures) const;

	// Try and enable profiling.  May not work on some platforms that don't support queries.
	void setProfilingEnabled(bool enabled);
	bool isProfilingEnabled() const { return query_profiling_enabled; }

	// The most recent GPU time of each timed pass, in seconds.  Only meaningful while profiling is enabled.  A pass's time is only
	// updated when its query result comes back, which can be a frame or two behind, so consecutive calls may return the same value.
	struct GPUPassTimes
	{
		double dynamic_depth_draw;
		double static_depth_draw;
		double pre_pass;
		double compute_ssao;
		double blur_ssao;
		double draw_opaque_obs;
		double draw_water;
		double decal_copy_buffers;
		double bloom;
		double fog_post_process;
		double final_imaging;
		double overlay_obs;
		double total;
	};
	GPUPassTimes getLastGPUPassTimes() const;

	// CPU time of the last draw() call, in seconds.  When the GPU is the bottleneck, this includes time the driver spends blocked waiting for it.
	double getLastDrawCPUTime() const { return last_draw_CPU_time; }

	// GPU time of each top-level section of draw(), in seconds, from timestamps recorded between the sections.  Unlike GPUPassTimes,
	// every section is timed every frame, and the sections cover the whole of draw(), so they sum to the total.  The results are a few frames behind.
	// Only filled in while profiling is enabled, and not on Emscripten (no timestamp queries).
	enum GPUSection
	{
		GPUSection_DataUpdates,				// data updates, anims, probes
		GPUSection_AuroraAndCloudEnvMap,
		GPUSection_ShadowMaps,
		GPUSection_FramebufferSetup,
		GPUSection_OutlineTexture,
		GPUSection_PrePassAndSSAO,
		GPUSection_OpaqueObs,
		GPUSection_AlphaPunchThroughObs,
		GPUSection_BackgroundEnvMap,
		GPUSection_Water,
		GPUSection_Decals,
		GPUSection_VolumetricClouds,
		GPUSection_SplatClouds,
		GPUSection_AlphaBlendedObs,
		GPUSection_TransparentObs,
		GPUSection_AlwaysVisibleObs,
		GPUSection_Outlines,
		GPUSection_DownsizeSetup,
		GPUSection_OITCompositing,
		GPUSection_Fog,
		GPUSection_DOFBlur,
		GPUSection_Bloom,
		GPUSection_FinalImaging,
		GPUSection_UIOverlays,
		NUM_GPU_SECTIONS
	};
	static const char* getGPUSectionName(GPUSection section);
	double getLastGPUSectionTime(GPUSection section) const { return last_gpu_section_times[section]; }
	double getLastCPUSectionTime(GPUSection section) const { return last_cpu_section_times[section]; } // CPU time spent in the section in the last frame, in seconds.  Includes any time blocked waiting for the GPU.

	struct DrawCounts
	{
		uint32 num_obs_in_frustum;
		uint32 num_batches_drawn;
		uint32 num_prog_changes;
		uint32 num_tris_drawn;
		uint32 depth_num_batches_drawn;
		uint32 depth_num_tris_drawn;
		uint32 num_multi_draw_indirect_calls; // In all passes in the frame.
		uint32 num_phong_uniform_buf_updates; // In all passes in the frame, including skipped ones.
		uint32 num_phong_uniform_buf_updates_skipped; // Skipped as the contents were the same as the last update.
		uint32 num_phong_texture_sets_bound; // In all passes in the frame.  Only when bindless textures aren't used.
		uint32 num_phong_texture_sets_already_bound; // Texture sets that were all bound already, so no binds were needed.
		uint64 num_opaque_frag_invocations; // Fragment shader invocations in the opaque pass, if counting is enabled (see setOpaqueFragInvocationCountingEnabled()), else 0.
	};
	DrawCounts getLastDrawCounts() const;

	// For measuring overdraw: when enabled, the fragment shader invocations in the opaque objects pass are counted with a pipeline statistics query.
	// The count is read back without stalling, so it lags the frame being drawn by a frame or more.  Returns false if not supported.
	bool setOpaqueFragInvocationCountingEnabled(bool enabled);

	bool runningInRenderDoc() const { return running_in_renderdoc; }
	//----------------------------------------------------------------------------------------

	//----------------------------------- Settings ----------------------------------------
	void setMSAASamples(int samples); // -1 to disable MSAA.
	int getMSAASamples() const { return settings.msaa_samples; }

	void setSSAOEnabled(bool ssao_enabled); // is SSR and SSGI enabled?
	bool isSSAOEnabled() const; // is SSR and SSGI enabled?

	bool openglDriverVendorIsIntel() const; // Works after opengl_vendor is set in initialise().
	bool openglDriverVendorIsATI() const; // Works after opengl_vendor is set in initialise().

	void setShadowMappingDetail(OpenGLEngineSettings::ShadowMappingDetail level);

	//---------- Irradiance probe runtime toggles ----------
	// All of these do nothing unless OpenGLEngineSettings::irradiance_probes_support was set before initialise().

	// Read sky irradiance from the probe atlas rather than from cosine_env_tex.  While the probes hold a resampled
	// copy of cosine_env_tex the two should be indistinguishable, so this is for A/B comparison.
	bool use_probe_irradiance;

	// With use_probe_irradiance: sample the probe grid rather than just the global sky probe.  Turning this off
	// gives spatially uniform sky irradiance, which should match cosine_env_tex.
	bool use_probe_grid;

	// With use_probe_grid: weight the 8 probes by the Chebyshev visibility test, which is what stops light
	// leaking through walls.  Off gives plain trilinear interpolation.
	bool use_probe_visibility;

	// Recapture stale probes as the camera moves.  Off leaves the atlas as it is, for inspecting a capture.
	bool probe_updates_enabled;

	// Per-frame capture budget.  Each probe is 6 face renders, so this trades convergence speed against frame time.
	int max_probe_captures_per_frame;

	// Draw a small sphere at each grid probe, shaded by its own irradiance.
	bool draw_probe_debug_spheres;

	bool irradianceProbesEnabled() const { return irradiance_probes.nonNull(); }
	//-----------------------------------------------------

	bool volumetricCloudsEnabled() const { return settings.volumetric_clouds_support && current_scene->draw_volumetric_clouds; }

	// Debugging: fill the directional cloud map with a test pattern instead of clouds, to see what reflective
	// materials' lookups do with it.  0 = off, 1 = one square per map texel, 2 = checkerboard in direction
	// space, 3 = diagonal stripes, 4 = map coordinates as red/green.  See cloudEnvDebugPattern() in
	// cloud_frag_shader.glsl.
	int cloud_env_debug_pattern = 0;

	// Returns pass names in an array of C strings.
	const char** getDebugPassViewNames() const;
	size_t getDebugPassViewNamesSize() const;
	void setCurDebugTexIndex(int index); // Set the current pass to show as a fullscreen quad coverting the main render.  index 0 = none/disable.


	bool shouldUseSharedTextures() const; // For sharing D3D11 textures with OpenGL

	void showShadowMappingDebugAABBs();
	//----------------------------------------------------------------------------------------


	void renderMaskMap(OpenGLTexture& mask_map_texture, const Vec2f& botleft_pos, float world_capture_width);
	bool anyMaskMapObjectsInRegion(const Vec2f& botleft_pos, float world_capture_width) const; // Returns false if renderMaskMap() for the region would draw no objects.


	void shaderFileChanged(); // Called by ShaderFileWatcherThread, from another thread.
	bool isShaderReloadPending() const { return shader_file_changed.getVal() != 0; } // Has a shader reload been requested, but not done yet?  (Done at the start of the next draw().)
	size_t getNumProgramsBuilding() const { return building_progs.size(); } // Number of shader programs still being compiled and linked in parallel.
private:
	static void staticInit();
	void checkCreateProfilingQueries();
	void loadMapsForSunDir();
	void buildObjectData(const Reference<GLObject>& object);
	void rebuildDenormalisedDrawData(GLObject& ob);
	void rebuildObjectDepthDrawBatches(GLObject& ob); // Also rebuilds the probe capture batches.
	void rebuildObjectProbeCaptureBatches(GLObject& ob);
	void updateMaterialDataOnGPU(const GLObject& ob, size_t mat_index);
	void calcCamFrustumVerts(float near_dist, float far_dist, Vec4f* verts_out) const;
	void assignLightsToObject(GLObject& ob);
	void rebuildObjectLightInfoForNewLight(const GLLight& light);
	void setObjectTransformData(GLObject& object); // Sets object ob_to_world_normal_matrix, ob_to_world_matrix_determinant and aabb_ws, then updates object data on GPU.
	void updateObjectDataOnGPU(GLObject& object);
	void updateObjectLightDataOnGPU(GLObject& object);
public:
	void assignShaderProgToMaterial(OpenGLMaterial& material, bool use_vert_colours, bool uses_instancing, bool uses_skinning, bool use_vert_tangents, bool position_w_is_oct16_normal);
private:
	// Set uniforms that are the same for every batch for the duration of this frame.
	void setSharedUniformsForProg(const OpenGLProgram& shader_prog, const Matrix4f& view_mat, const Matrix4f& proj_mat);
	void drawBatch(const GLObject& ob, const GLObjectBatchDrawInfo& batch, uint32 batch_index);
public:
	void addDebugSphere(const Vec4f& centre, float radius, const Colour4f& col);
	void addDebugAABB(const js::AABBox& aabb, const Colour4f& col);
	void addDebugLine(const Vec4f& start_point, const Vec4f& end_point, float radius, const Colour4f& col);
	void addDebugPlane(const Vec4f& point_on_plane, const Vec4f& plane_normal, float plane_draw_width, const Colour4f& col);
	void addDebugLinesForFrustum(const Vec4f* frustum_verts_ws, const Vec4f& t, float line_rad, const Colour4f& line_col);

public:
	static void getUniformLocations(Reference<OpenGLProgram>& prog);
	static void setStandardTextureUnitUniformsForProgram(const OpenGLProgram& program);
private:
	static void doSetStandardTextureUnitUniformsForBoundProgram(const OpenGLProgram& program);
	void setUniformsForPhongProg(const GLObject& ob, const OpenGLMaterial& opengl_mat, PhongUniforms& uniforms) const;
	void bindTexturesForPhongProg(const OpenGLMaterial& opengl_mat);
	void partiallyClearBuffer(const Vec2f& begin, const Vec2f& end);
	Matrix4f getReverseZMatrixOrIdentity() const;

	OpenGLProgramRef getProgramWithFallbackOnError(const ProgramKey& key);

	OpenGLProgramRef getPhongProgram(const ProgramKey& key); // Throws glare::Exception on shader compilation failure.
	void doPostBuildForPhongProgram(OpenGLProgramRef phong_prog);
	OpenGLProgramRef getTransparentProgram(const ProgramKey& key); // Throws glare::Exception on shader compilation failure.
	void doPostBuildForTransparentProgram(OpenGLProgramRef prog);
	OpenGLProgramRef getImposterProgram(const ProgramKey& key); // Throws glare::Exception on shader compilation failure.
	OpenGLProgramRef getDepthDrawProgram(const ProgramKey& key); // Throws glare::Exception on shader compilation failure.
	void doPostBuildForDepthDrawProgram(OpenGLProgramRef prog);
	OpenGLProgramRef getDepthDrawProgramWithFallbackOnError(const ProgramKey& key);
	OpenGLProgramRef buildEnvProgram();
	void buildDownsizeAndBlurPrograms();
	void buildFogPostProcessProg();
	void buildVolumetricCloudProgs();
	OpenGLProgramRef buildAuroraProgram();
	OpenGLProgramRef buildComputeSSAOProg();
	OpenGLProgramRef buildProbeBakeFromCubeMapProg();
	OpenGLProgramRef buildProbeCaptureEnvProgram();
	OpenGLProgramRef buildProbeConvolveProg();
	void bakeGlobalSkyProbe();
	void setProbeGridUniforms(MaterialCommonUniforms& common_uniforms);
	OpenGLProgramRef buildProbeDebugProg();
	void drawProbeDebugSpheres(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
public:
	// Render the 6 cube faces around probe_pos into the capture texture.  capture_radius bounds how far out
	// geometry is gathered.
	void captureProbe(const Vec4f& probe_pos, float capture_radius = 30.f);
	void convolveProbeCaptureToTile(int probe_index); // Convolve that capture into a probe tile in the irradiance atlas.
	void captureProbeGrid(const Vec4f& grid_centre); // Capture and convolve every grid probe.  Blocking; debug only.
	void updateProbes(); // Recentre the probe window on the camera and recapture a few stale probes.  Once per frame.

	// Zero the irradiance atlas, so the next captures restart the bounce sequence from black instead of
	// continuing it.  Captures shade from the grid, so a capture into a non-zero atlas adds a bounce to what is
	// already there - call this first when you want a clean rebake rather than another iteration.
	void clearProbeIrradianceAtlas();
#if !defined(EMSCRIPTEN)
	void debugDumpFloatFrameBuffer(FrameBuffer& framebuffer, int w, int h, const std::string& path); // Write as EXR plus a normalised PNG.
	void debugDumpProbeCapture(const std::string& path); // Write the 6 captured cube faces, side by side.
	void debugDumpProbeAtlas(const std::string& path);   // Write the whole irradiance atlas.
	void debugDumpCloudEnvMap(const std::string& path);  // Write the directional cloud map used for reflections.
#endif
private:
	OpenGLProgramRef buildBlurSSAOProg();
	OpenGLProgramRef buildPrepassResolveProg();
	OpenGLProgramRef buildFinalImagingProg();
public:
	OpenGLProgramRef buildProgram(const string_view shader_name_prefix, const ProgramKey& key); // Throws glare::Exception on shader compilation failure.
	void doPostBuildForWaterOrParticipatingMediaProgram(OpenGLProgramRef prog);
	uint32 getAndIncrNextProgramIndex() { return next_program_index++; }
	void addProgram(OpenGLProgramRef);

	glare::TaskManager* getMainTaskManager() { return main_task_manager; }
	const glare::TaskManager* getMainTaskManager() const { return main_task_manager; }
	const glare::TaskManager* getHighPriorityTaskManager() const { return high_priority_task_manager; }

	uint64 getMaxTexCPUMemUsage() const { return max_tex_CPU_mem_usage; }
	uint64 getMaxTexGPUMemUsage() const { return max_tex_GPU_mem_usage; }
	size_t getNumUsedTextures() const { return opengl_textures.numUsedItems(); }
	size_t getNumUnusedTextures() const { return opengl_textures.numUnusedItems(); }
	size_t getNumTotalTextures() const { return opengl_textures.size(); }

	void textureBecameUnused(OpenGLTexture* tex); // Threadsafe - can call from any thread.
	void textureBecameUsed(const OpenGLTexture* tex);
	static void GPUMemAllocated(size_t size);
	static void GPUMemFreed(size_t size);
	static size_t getTotalGPUMemAllocated();

	GLuint allocTextureName();

	// Remove all unused (cached) textures from opengl_textures.  Textures that are still in use, e.g. that are referenced by a material of an
	// inserted object, are left alone.
	void clearTextureCache();

private:
	void processBecameUnusedTexKeys();
	bool removeLRUUnusedTexture(); // Remove the least-recently-used unused texture.  Returns false if there were no unused textures to remove.
	void trimTextureUsage();
	void bindMeshData(const OpenGLMeshRenderData& mesh_data);
	void bindMeshData(const GLObject& ob);
	bool checkUseProgram(const OpenGLProgram* prog);
	bool checkUseProgram(uint32 prog_index);
	void submitBufferedDrawCommands();
	void sortBatchDrawInfos();
	void flushDrawCommandsAndUnbindPrograms();
	void sortBatchDrawInfoWithDists();
	int getCameraShadowMappingPlanesAndAABB(float near_dist, float far_dist, float max_shadowing_dist, Planef* shadow_clip_planes_out, js::AABBox& shadow_vol_aabb_out);
	void expandPerObVertDataBuffer();
	void expandPhongBuffer();
	void expandJointMatricesBuffer(size_t min_extra_needed);
	void checkMDIGPUDataCorrect();
	int allocPerObVertDataBufferSpot();
	void addDebugVisForShadowFrustum(const Vec4f frustum_verts_ws[8], float max_shadowing_dist, const Planef clip_planes[18], int num_clip_planes_used);
	void renderToShadowMapDepthBuffer();
	void doOITCompositing();
	void doDOFBlur(OpenGLTexture* colour_tex_input);
	void doFogPostProcess(OpenGLTexture* colour_tex_input, const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void doVolumetricCloudPass();
	void drawCloudEnvMap();
	void doBloomPostProcess(OpenGLTexture* colour_tex_input);
	void doFinalImaging(OpenGLTexture* colour_tex_input);
	void drawUIOverlayObjects(const Matrix4f& reverse_z_matrix);
	void generateOutlineTexture(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawOutlinesAroundSelectedObjects();
	void drawAlwaysVisibleObjects(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawTransparentMaterialBatches(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawColourAndDepthPrePass(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void computeSSAO(const Matrix4f& proj_matrix);
	void drawNonTransparentMaterialBatches(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawProbeCaptureBatches(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawWaterObjects(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawDecals(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawAlphaBlendedObjects(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawAlphaPunchThroughObjects(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawSplatClouds(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawParticles(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	bool allocSplatAccumBuffersIfNeeded(); // Allocates the buffers splat clouds blend into, matching the main colour buffer.  Returns false if they're unavailable.
	void resolveSplatAccumBuffer(); // Composites the splat accumulation buffer onto the main colour buffer, undoing the engine's display transform once.
public:
	// Renders Gaussian splat clouds.  Owned by the engine, and cheap until the first cloud is registered with it: it
	// doesn't build its shaders until then.  draw() drives it, so callers only need addObject()/removeObject().
	GaussianSplatRenderer& getSplatRenderer() { return *splat_renderer.ptr(); }

	// Draws GPU particle systems.  Owned by the engine, and cheap until the first emitter is registered with it: it
	// doesn't build its shaders or allocate any buffers until then.  draw() both simulates and draws it, so callers
	// only need addEmitter()/removeEmitter().
	ParticleRenderer& getParticleRenderer() { return *particle_renderer.ptr(); }

	// Builds ParticleRenderer's billboard program.  Built here because its fragment shader uses the engine's lighting and
	// shadowing.  The uniform blocks and standard texture units are set up once linking has finished, which with parallel
	// shader compilation is in a later frame.
	OpenGLProgramRef buildParticleDrawProgram(const OpenGLProgramExtraArgs& extra_args);

	// Binds a particle texture to the texture unit the particle draw program's diffuse_tex sampler reads.  Called by ParticleRenderer while drawing.
	void bindParticleTexture(const OpenGLTexture& texture);
private:
	void doPostBuildForParticleDrawProgram(OpenGLProgramRef prog);
	void drawBackgroundEnvMap(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);
	void drawAuroraTex();
	void buildPrograms();
	void finishBuildingProg(OpenGLProgram* prog);
	void bindStandardTexturesToTextureUnits();
	void bindStandardShadowMappingDepthTextures();

	static bool static_init_done;
	bool init_succeeded;
	std::string initialisation_error_msg;
	
	Reference<OpenGLMeshRenderData> line_meshdata;
	Reference<OpenGLMeshRenderData> sphere_meshdata;
	Reference<OpenGLMeshRenderData> arrow_meshdata;
	Reference<OpenGLMeshRenderData> cube_meshdata;
	Reference<OpenGLMeshRenderData> unit_quad_meshdata;
	Reference<OpenGLMeshRenderData> cylinder_meshdata;
	Reference<OpenGLMeshRenderData> sprite_quad_meshdata;


	js::Vector<const OverlayObject*, 16> temp_obs;


	//uint64 num_face_groups_submitted;
	uint32 num_indices_submitted;
	//uint64 num_aabbs_submitted;

public:
	std::string preprocessor_defines;
	std::string preprocessor_defines_with_common_vert_structs;
	std::string preprocessor_defines_with_common_frag_structs;
	std::string cloud_march_glsl; // Appended to the frag defines of programs that march clouds.  Empty unless volumetric clouds are supported.
	std::string vert_utils_glsl;
	std::string frag_utils_glsl;
	std::string version_directive;
private:

	// Map from preprocessor defs to built program.
	std::map<ProgramKey, OpenGLProgramRef> progs;
	std::vector<OpenGLProgramRef> prog_vector; // prog_vector[i]->program_index == i.
	OpenGLProgramRef fallback_phong_prog;
	OpenGLProgramRef fallback_transparent_prog;
	OpenGLProgramRef fallback_depth_prog;
	uint32 next_program_index;
	std::vector<OpenGLProgram*> building_progs;

	Reference<OpenGLProgram> env_prog;

	ImageMapFloatRef fbm_imagemap;
	Reference<OpenGLTexture> fbm_tex;
	Reference<OpenGLTexture> fbm_slope_tex; // x and y slope of fbm_tex.  Used for perturbing the snow normal, see snowGradient() in phong_frag_shader.glsl.
	Reference<OpenGLTexture> detail_tex[4];
	Reference<OpenGLTexture> detail_normal_map[4];
	Reference<OpenGLTexture> detail_heightmap[4];
	Reference<OpenGLTexture> blue_noise_tex;
	Reference<OpenGLTexture> noise_tex;
	Reference<OpenGLTexture> cirrus_tex; // May be NULL, set by setCirrusTexture().
	Reference<OpenGLTexture> aurora_tex;

	// Tiling 3D noise volumes the cloud raymarch shapes its clouds from.  See CloudNoise.h.
	// NULL unless OpenGLEngineSettings::volumetric_clouds_support is set.
	Reference<OpenGLTexture> cloud_shape_tex;
	Reference<OpenGLTexture> cloud_detail_tex;

	// Lat-long map of the clouds in each world-space direction, read by reflective materials.  One band of rows is
	// rebuilt each frame (see drawCloudEnvMap()).  rgb = scattered radiance, a = transmittance.  See sampleCloudEnvMap() in frag_utils.glsl.
	Reference<OpenGLTexture> cloud_env_texture;
	Reference<FrameBuffer> cloud_env_framebuffer;
	int cloud_env_next_band = -1; // Band of rows of cloud_env_texture to draw next, or -1 to draw all of it.

	Reference<OpenGLTexture> dummy_black_tex;
	Reference<OpenGLTexture> dummy_black_array_tex; // A 1x1 array texture with 1 layer.  Its bindless handle is used for material array textures that are absent, see setUniformsForPhongProg().
	Reference<OpenGLTexture> dummy_depth_tex; // A 1x1 PCF depth texture, bound to shadow map units when shadow maps (or static shadow maps) are disabled so WebGL doesn't warn about unbound sampler2DShadow uniforms.
	Reference<OpenGLTexture> cosine_env_tex;
	Reference<OpenGLTexture> specular_env_tex;
	//Reference<OpenGLTexture> snow_ice_normal_map;
	Reference<OpenGLTexture> snow_track_tex;

	Reference<IrradianceProbes> irradiance_probes;
	Reference<OpenGLProgram> probe_bake_from_cubemap_prog;
	Reference<OpenGLProgram> probe_capture_env_prog;
	Reference<OpenGLProgram> probe_convolve_prog;
	int probe_convolve_capture_tex_location;
	int probe_convolve_capture_depth_tex_location;
	int probe_convolve_tile_origin_location;
	int probe_convolve_depth_mode_location;
	int probe_convolve_near_clip_location;
	int probe_convolve_max_dist_location;
	Reference<OpenGLProgram> probe_debug_prog;
	int probe_debug_sphere_pos_radius_location;
	int probe_debug_probe_index_location;
	int probe_bake_source_cube_tex_location;
	int probe_bake_tile_origin_location;
	int probe_bake_env_phi_location;
	bool global_sky_probe_needs_bake; // Set when cosine_env_tex changes; the bake happens at the start of the next draw().

	Reference<OpenGLTexture> water_caustics_texture; // GL_TEXTURE_2D_ARRAY, one layer per caustic animation frame.

	Reference<OpenGLProgram> overlay_prog;
	int overlay_diffuse_colour_location;
	int overlay_flags_location;
	int overlay_diffuse_tex_location;
	int overlay_texture_matrix_location;
	int overlay_clip_min_coords_location;
	int overlay_clip_max_coords_location;

	Reference<OpenGLProgram> clear_prog;

	Reference<OpenGLProgram> outline_prog_no_skinning; // Used for drawing constant flat shaded pixels currently.
	Reference<OpenGLProgram> outline_prog_with_skinning; // Used for drawing constant flat shaded pixels currently.

	Reference<OpenGLProgram> edge_extract_prog;
	int edge_extract_tex_location;
	int edge_extract_col_location;
	int edge_extract_line_width_location;

	Reference<OpenGLProgram> compute_ssao_prog;
	int compute_ssao_normal_tex_location;
	int compute_ssao_depth_tex_location;
	int compute_ssao_num_steps_location;
	int blur_ssao_depth_normal_tex_location;

	UniqueRef<SSRBlurPyramid> ssr_blur_pyramid; // Blurs the SSR trace output.  Built along with the SSAO progs.

	Colour4f outline_colour;
	float outline_width_px;

	Reference<OpenGLProgram> downsize_prog;
	Reference<OpenGLProgram> downsize_from_main_buf_prog;
	Reference<OpenGLProgram> gaussian_blur_prog;

	Reference<OpenGLProgram> final_imaging_prog; // Adds bloom, tonemaps

	Reference<OpenGLProgram> draw_aurora_tex_prog;

	Reference<OpenGLProgram> blur_ssao_prog;

	Reference<OpenGLProgram> prepass_resolve_prog;
	int prepass_resolve_colour_tex_location;
	int prepass_resolve_normal_tex_location;
	int prepass_resolve_depth_tex_location;
	int prepass_resolve_num_samples_location;

	Reference<OpenGLProgram> OIT_composite_prog;
	Reference<OpenGLProgram> dof_blur_prog;
	int dof_blur_depth_tex_location;
	int dof_blur_strength_location;
	int dof_blur_focus_distance_location;

	Reference<OpenGLProgram> fog_post_prog;
	int fog_post_depth_tex_loc = -1;

	Reference<OpenGLProgram> cloud_prog; // Raymarches the cloud layer at half resolution.
	int cloud_depth_tex_loc = -1;
	int cloud_shape_tex_loc = -1;
	int cloud_detail_tex_loc = -1;

	// Raymarches the clouds into a lat-long map of directions, for reflective materials to look up.
	Reference<OpenGLProgram> cloud_env_prog;
	int cloud_env_depth_tex_loc = -1;
	int cloud_env_debug_pattern_loc = -1;
	int cloud_env_shape_tex_loc = -1;
	int cloud_env_detail_tex_loc = -1;

	Reference<OpenGLProgram> cloud_composite_prog; // Upsamples the cloud buffer onto the scene colour.
	int cloud_composite_depth_tex_loc = -1;
	int cloud_composite_cloud_tex_loc = -1;


	//size_t vert_mem_used; // B
	//size_t index_mem_used; // B

	std::string data_dir;
	std::string shaders_dir;
public:
	std::vector<std::string> additional_shader_dirs; // For ShaderFileWatcherThread
private:
	ReloadShadersCallback* reload_shaders_callback;

private:
	OverlayObjectRef clear_buf_overlay_ob;
	std::vector<OverlayObjectRef> texture_debug_preview_overlay_obs;
	OverlayObjectRef large_debug_overlay_ob;
	OverlayObjectRef crosshair_overlay_ob;

	ManagerWithCache<OpenGLTextureKey, Reference<OpenGLTexture>, OpenGLTextureKeyHasher> opengl_textures;
private:
	Reference<OpenGLMeshRenderData> outline_quad_meshdata;
	OpenGLMaterial outline_edge_mat; // Material for drawing the actual edge overlay.


	std::unordered_set<GLObject*> selected_objects;

	bool draw_wireframes;

	GLObjectRef debug_arrow_ob;
	GLObjectRef debug_sphere_ob;

	std::map<const GLObject*, std::vector<GLObjectRef>> debug_joint_obs;

	std::vector<GLObjectRef> debug_draw_obs;


	float current_time;

	Reference<TextureServer> texture_server;

	Reference<FrameBuffer> target_frame_buffer;

	// Frame grab requested with requestFrameGrab(), done in the next draw() call.
	AsyncFrameGrabber* frame_grabber = nullptr; // Non-null if a grab is requested.
	int frame_grab_dest_w = 0;
	int frame_grab_dest_h = 0;
	double frame_grab_time = 0; // Caller-supplied timestamp, not used by the engine.  Passed through to the grabbed frame, which completes a few frames later.

	glare::TaskManager* main_task_manager; // Used for building 8-bit texture data (DXT compression, mip-map data building).
	glare::TaskManager* high_priority_task_manager; // For short, processor intensive tasks that the main thread depends on, such as computing animation data for the current frame
public:
	std::string opengl_vendor;
	std::string opengl_renderer;
	std::string opengl_version;
	std::string glsl_version;

	bool texture_compression_s3tc_support;
	bool texture_compression_ETC_support;
	bool texture_compression_BC6H_support;
	bool GL_ARB_bindless_texture_support;
	bool clip_control_support;
	bool GL_ARB_shader_storage_buffer_object_support;
	bool GL_ARB_pipeline_statistics_query_support;
	bool parallel_shader_compile_support;
	bool EXT_color_buffer_float_support;
	bool float_texture_filtering_support;
	bool GL_EXT_memory_object_support;
	bool GL_EXT_memory_object_win32_support;
	bool GL_EXT_win32_keyed_mutex_support;
	float max_anisotropy;
	int max_texture_size;
	bool use_bindless_textures;
	bool use_multi_draw_indirect;
	bool use_ob_and_mat_data_gpu_resident; // Is both per-object and per-material data kept on the GPU?
	bool ob_data_gpu_resident; // Is per-object data kept in per_ob_vert_data_buffer?
	void bindPerObjectVertDataToProgram(OpenGLProgramRef prog);
	bool use_reverse_z;
	bool use_scatter_shader; // Use scatter shader for data updates
	bool use_order_indep_transparency;
	bool normal_texture_is_uint;
	bool EXT_disjoint_timer_query_webgl2_support;
	bool binding_point_layout_qualifier_support;

	OpenGLEngineSettings settings;

	bool add_debug_obs;
private:
	std::unordered_set<Reference<OpenGLScene>, OpenGLSceneHash> scenes;
	Reference<OpenGLScene> current_scene;

	PCG32 rng;

	uint64 last_num_obs_in_frustum;
	uint64 last_num_alpha_test_batches;

	js::Vector<BatchDrawInfo, 16> temp_batch_draw_info;
	js::Vector<BatchDrawInfo, 16> temp2_batch_draw_info; // Used for temporary working space while sorting temp_batch_draw_info
	js::Vector<BatchDrawInfoWithDist, 16> batch_draw_info_dist;
	js::Vector<BatchDrawInfoWithDist, 16> temp_batch_draw_info_dist;

	UniqueRef<GaussianSplatRenderer> splat_renderer;
	UniqueRef<ParticleRenderer> particle_renderer;
public:
	// What drawSplatClouds() actually drew last frame, after frustum culling.  Read by
	// GaussianSplatRenderer::getDiagnostics(); comparing these against the totals is how you tell whether culling is
	// doing anything for the current view.
	uint64 last_num_splat_clouds_drawn;
	uint64 last_num_splats_drawn;
private:

	// Working space for drawSplatClouds()'s ordering pass, kept to avoid allocating every frame.
	js::Vector<const GLObject*, 16> visible_splat_clouds;
	js::Vector<SplatCloudRange, 16> splat_cloud_range_stack;
	std::vector<uint32> temp_counts;
	uint32 num_prog_changes;
	uint32 num_vao_binds;
	uint32 num_vbo_binds;
	uint32 num_index_buf_binds;

	Reference<TimestampQuery> start_query;
	Reference<TimestampQuery> end_query;

	void endGPUSection(GPUSection section);
	Reference<TimestampQuery> gpu_section_end_queries[NUM_GPU_SECTIONS]; // [i] is recorded at the end of section i, once per frame.
	int next_gpu_section; // Index of the section in progress in this frame.
	double last_gpu_section_times[NUM_GPU_SECTIONS];
	Timer cpu_section_timer; // Reset at the start of draw().
	double cpu_section_begin_time;
	double last_cpu_section_times[NUM_GPU_SECTIONS];

	Reference<Query> dynamic_depth_draw_gpu_timer;
	Reference<Query> static_depth_draw_gpu_timer;
	Reference<Query> draw_opaque_obs_gpu_timer;
	Reference<Query> col_and_depth_pre_pass_gpu_timer;
	Reference<Query> compute_ssao_gpu_timer;
	Reference<Query> blur_ssao_gpu_timer;
	Reference<Query> decal_copy_buffers_timer;
	Reference<Query> draw_overlays_gpu_timer;
	Reference<Query> bloom_gpu_timer;
	Reference<Query> final_imaging_gpu_timer;
	Reference<Query> fog_post_process_gpu_timer;
	Reference<Query> draw_water_gpu_timer;
	Reference<BufferedTimeElapsedQuery> buffered_total_timer;
	
	uint32 last_num_prog_changes;
	uint32 last_num_batches_bound;
	uint32 last_num_vao_binds;
	uint32 last_num_vbo_binds;
	uint32 last_num_index_buf_binds;
	uint32 last_num_indices_drawn;
	uint32 last_num_face_culling_changes;

	uint32 depth_draw_last_num_prog_changes;
	uint32 depth_draw_last_num_face_culling_changes;
	uint32 depth_draw_last_num_batches_bound;
	uint32 depth_draw_last_num_vao_binds;
	uint32 depth_draw_last_num_vbo_binds;
	uint32 depth_draw_last_num_indices_drawn;
public:
	double last_total_draw_GPU_time;
	double last_draw_opaque_sort_time;
private:
	uint32 last_num_animated_obs_processed;

	uint32 last_num_decal_batches_drawn;

	uint32 num_multi_draw_indirect_calls;

	Timer fps_display_timer;
	int num_frames_since_fps_timer_reset;


	double last_anim_update_duration;
public:
	double last_draw_CPU_time;
private:
	double last_fps;

	bool query_profiling_enabled;

#if defined(EMSCRIPTEN) || defined(__APPLE__)
	// For working around a bug on Mac with changing the phong uniform buffer between rendering batches (see https://issues.chromium.org/issues/338348430)
	#define MULTIPLE_PHONG_UNIFORM_BUFS_SUPPORT 1
#endif

	uint32 current_bound_phong_uniform_buf_ob_index;
#if MULTIPLE_PHONG_UNIFORM_BUFS_SUPPORT
	UniformBufObRef phong_uniform_buf_obs[64];
#else
	UniformBufObRef phong_uniform_buf_ob; // Used for transparent mats also.
	void updatePhongUniformBuf(const PhongUniforms& uniforms);
	PhongUniforms last_phong_uniforms; // The contents of phong_uniform_buf_ob, so updating it with the same contents again can be skipped.
	bool last_phong_uniforms_valid;
#endif
public:
	static const int NUM_PHONG_TEXTURE_UNITS = 8;
private:
	void invalidatePhongTextureBindings(); // Call when something else may have bound textures to the phong texture units.
	// Bind texture to a phong texture unit, unless bound_phong_textures says it is already bound there.
	void bindTextureToPhongTextureUnit(const OpenGLTexture& texture, int texture_unit_index);
	// The textures bound to the phong texture units by bindTextureToPhongTextureUnit(), or NULL if not known.
	// NOTE: These are compared by pointer, so if a texture were destroyed and a new one allocated at the same address (the ABA problem), a needed bind could be skipped.
	// That can't happen as long as these are invalidated at the start of each draw() and captureProbe() (the only phong drawing entry points), and textures aren't destroyed
	// during them.  Post-processing passes also bind textures to these units, which is another reason to invalidate on entry.
	const OpenGLTexture* bound_phong_textures[NUM_PHONG_TEXTURE_UNITS];

	// Stats on how much of the per-draw state setting is redundant.  Reset each frame.
	uint32 num_phong_uniform_buf_updates;
	uint32 num_phong_uniform_buf_updates_skipped;
	uint32 num_phong_texture_sets_bound;
	uint32 num_phong_texture_sets_already_bound;

	bool count_opaque_frag_invocations; // See setOpaqueFragInvocationCountingEnabled().
	GLuint opaque_frag_invocations_query; // 0 if not created yet.
	bool opaque_frag_invocations_query_pending; // Has the query been issued, without its result being read back yet?
	uint64 last_num_opaque_frag_invocations;

	bool main_depth_copy_up_to_date; // True when main_depth_copy_texture matches main_depth_renderbuffer, to avoid redundant full-screen MSAA depth blits.

	UniformBufObRef material_common_uniform_buf_ob;
	UniformBufObRef depth_uniform_buf_ob;
	UniformBufObRef shared_vert_uniform_buf_ob;
	UniformBufObRef per_object_vert_uniform_buf_ob;
	UniformBufObRef joint_matrices_buf_ob;
	UniformBufObRef ob_joint_and_mat_indices_uniform_buf_ob;
	UniformBufObRef fog_settings_uniform_buf_ob;
	UniformBufObRef cloud_settings_uniform_buf_ob;

	// Some temporary vectors:
	js::Vector<Matrix4f, 16> temp_matrices;


	// For MDI:
	glare::Array<uint32> ob_and_mat_indices_buffer;
	SSBORef ob_and_mat_indices_ssbo;
	OpenGLCircularBuffer ob_and_mat_indices_circ_buf;

	DrawIndirectBufferRef draw_indirect_buffer;
	OpenGLCircularBuffer draw_indirect_circ_buf;

	glare::Array<DrawElementsIndirectCommand> draw_commands_buffer;
	size_t num_draw_commands; // Number of draw commands currently in draw_commands_buffer, also number of tuples in ob_and_mat_indices_buffer.
	
	GLenum current_index_type;
	const OpenGLProgram* current_bound_prog;
	uint32 current_bound_prog_index;
	const VAO* current_bound_VAO;
	const GLObject* current_uniforms_ob; // Last object for which we uploaded joint matrices, and set the per_object_vert_uniform_buf_ob.  Used to stop uploading the same uniforms repeatedly for the same object.

	
public:
	PrintOutput* print_output; // May be NULL

	uint64 tex_CPU_mem_usage; // Running sum of CPU RAM used by inserted textures.
	uint64 tex_GPU_mem_usage; // Running sum of GPU RAM used by inserted textures.

	uint64 max_tex_CPU_mem_usage;
	uint64 max_tex_GPU_mem_usage;

	VertexBufferAllocatorRef vert_buf_allocator;

	uint64 total_available_GPU_mem_B; // Set by NVidia drivers
	uint64 total_available_GPU_VBO_mem_B; // Set by AMD drivers

	Reference<glare::Allocator> mem_allocator;

private:
	//glare::PoolAllocator object_pool_allocator;

	SSBORef light_buffer; // SSBO
	UniformBufObRef light_ubo; // UBO for Mac.

	std::set<int> light_free_indices;

	std::set<int> per_ob_vert_data_free_indices;
	SSBORef per_ob_vert_data_buffer; // SSBO

	std::set<int> phong_buffer_free_indices;
	SSBORef phong_buffer; // SSBO

	SSBORef joint_matrices_ssbo;
	Reference<glare::BestFitAllocator> joint_matrices_allocator;

	glare::AtomicInt shader_file_changed;

	ThreadManager thread_manager; // For ShaderFileWatcherThread

	bool running_in_renderdoc;

	js::Vector<GLObject*, 16> animated_obs_to_process;
	std::vector<Reference<glare::Task>> animated_objects_tasks;
	Reference<glare::TaskGroup> animated_objects_task_group;


	js::Vector<uint8, 16> data_updates_buffer;
	SSBORef data_updates_ssbo;
	OpenGLProgramRef scatter_data_prog;

	TextureAllocator texture_allocator;
public:
	Reference<FrameBuffer> mask_map_frame_buffer;
private:
	Reference<FrameBuffer> aurora_tex_frame_buffer;

	AsyncTextureLoader* async_texture_loader;
	std::vector<AsyncTextureLoadingHandle> loading_handles;

public:
	Mutex texture_names_mutex;
	std::vector<GLuint> texture_names;

	uint64 getInitialThreadID() const { return initial_thread_id; }
private:
	uint64 initial_thread_id;

	Mutex became_unused_tex_keys_mutex;
	std::vector<OpenGLTextureKey> became_unused_tex_keys GUARDED_BY(became_unused_tex_keys_mutex);
};


#ifdef _WIN32
#pragma warning(pop)
#endif


#define checkForOpenGLErrorsAtLocation() (doCheckForOpenGLErrorsAtLocation((__LINE__), (__FILE__)))


void checkForOpenGLErrors();
void doCheckForOpenGLErrorsAtLocation(long line, const char* file);
void checkUniformBlockSize(OpenGLProgramRef prog, const char* block_name, size_t target_size);
void bindShaderStorageBlockToProgram(OpenGLProgramRef prog, const char* name, int binding_point_index);
std::string preprocessorDefsForKey(const ProgramKey& key);


// Removes a GLObject from the OpenGLEngine if the object reference is non-null.
// Sets object reference to null also.
inline void checkRemoveObAndSetRefToNull(const Reference<OpenGLEngine>& engine, Reference<GLObject>& gl_ob)
{
	if(gl_ob)
	{
		engine->removeObject(gl_ob);
		gl_ob = nullptr;
	}
}


inline void checkRemoveObAndSetRefToNull(OpenGLEngine& engine, Reference<GLObject>& gl_ob)
{
	if(gl_ob)
	{
		engine.removeObject(gl_ob);
		gl_ob = nullptr;
	}
}


inline void checkRemoveOverlayObAndSetRefToNull(OpenGLEngine* engine, Reference<OverlayObject>& gl_ob)
{
	if(gl_ob)
	{
		if(engine)
			engine->removeOverlayObject(gl_ob);
		gl_ob = nullptr;
	}
}
