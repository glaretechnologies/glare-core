/*=====================================================================
OpenGLEngine.cpp
----------------
Copyright Glare Technologies Limited 2023 -
=====================================================================*/
#include "OpenGLEngine.h"


#include "IncludeOpenGL.h"
#include "OpenGLProgram.h"
#include "OpenGLShader.h"
#include "RenderBuffer.h"
#include "AsyncFrameGrabber.h"
#include "ShadowMapping.h"
#include "IrradianceProbes.h"
#include "CloudNoise.h"
#include "OpenGLExtensions.h"
#include "GLMeshBuilding.h"
#include "MeshPrimitiveBuilding.h"
#include "OpenGLMeshRenderData.h"
#include "GaussianSplatRenderer.h"
#include "ParticleRenderer.h"
#include "SSRBlurPyramid.h"
#include "AsyncTextureLoader.h"
#include "Query.h"
#include "TimestampQuery.h"
#include "BufferedTimeElapsedQuery.h"
#include "TextureLoading.h"
#include "../graphics/TextureProcessing.h"
#include "../graphics/ImageMap.h"
#include "../graphics/SRGBUtils.h"
#include "../graphics/PerlinNoise.h"
#include "../graphics/BatchedMesh.h"
//#include "../utils/IncludeHalf.h"
#ifndef NO_EXR_SUPPORT
#include "../graphics/EXRDecoder.h"
#include "../graphics/PNGDecoder.h"
#endif
#include "../graphics/imformatdecoder.h"
#include "../graphics/CompressedImage.h"
#include "../indigo/TextureServer.h"
#include "../utils/FileWatcherThread.h"
#include "../utils/TestUtils.h"
#include "../maths/vec3.h"
#include "../maths/GeometrySampling.h"
#include "../maths/matrix3.h"
#include "../utils/Lock.h"
#include "../utils/Timer.h"
#include "../utils/Platform.h"
#include "../utils/FileUtils.h"
#include "../utils/Reference.h"
#include "../utils/StringUtils.h"
#include "../utils/Exception.h"
#include "../utils/BitUtils.h"
#include "../utils/Vector.h"
#include "../utils/Task.h"
#include "../utils/ArrayRef.h"
#include "../utils/TaskManager.h"
#include "../utils/Sort.h"
#include "../utils/ContainerUtils.h"
#include "../utils/RuntimeCheck.h"
#include "../utils/BestFitAllocator.h"
#include "../utils/PlatformUtils.h"
#include <algorithm>
#include <tracy/Tracy.hpp>
#include <tracy/TracyOpenGL.hpp>
#if EMSCRIPTEN
#define GL_GLEXT_PROTOTYPES 1
#include <GLES3/gl2ext.h>
#define glClipControl glClipControlEXT
#endif


// https://www.khronos.org/registry/OpenGL/extensions/EXT/EXT_texture_filter_anisotropic.txt
#define GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT				0x84FF
#define GL_COMPRESSED_RGB_BPTC_UNSIGNED_FLOAT			0x8E8F

// https://developer.download.nvidia.com/opengl/specs/GL_NVX_gpu_memory_info.txt
#define GPU_MEMORY_INFO_DEDICATED_VIDMEM_NVX			0x9047
#define GPU_MEMORY_INFO_TOTAL_AVAILABLE_MEMORY_NVX		0x9048
#define GPU_MEMORY_INFO_CURRENT_AVAILABLE_VIDMEM_NVX	0x9049

// https://www.khronos.org/registry/OpenGL/extensions/ATI/ATI_meminfo.txt
#define VBO_FREE_MEMORY_ATI								0x87FB
#define TEXTURE_FREE_MEMORY_ATI							0x87FC

// Just for Mac
#ifndef GL_SHADER_STORAGE_BUFFER
#define GL_SHADER_STORAGE_BUFFER						0x90D2
#endif
#ifndef GL_COMPUTE_SHADER
#define GL_COMPUTE_SHADER								0x91B9
#endif

#define GL_LOWER_LEFT									0x8CA1
#define GL_ZERO_TO_ONE									0x935F
#define GL_NEGATIVE_ONE_TO_ONE							0x935E


// Use circular buffers for feeding draw commands and object indices to multi-draw-indirect?
// Currently this has terrible performance, so don't use, but should in theory be better.
// #define USE_CIRCULAR_BUFFERS_FOR_MDI	1

// If Using a core OpenGL profile, data has to come from a GPU buffer, not a client buffer.
// See https://github.com/KhronosGroup/OpenGL-API/issues/65
#define USE_DRAW_INDIRECT_BUFFER_FOR_MDI 1


// mat_common_flags values.  Should be same as in common_frag_structures.glsl
#define CLOUD_SHADOWS_FLAG					1
#define DO_SSAO_FLAG						2
#define DOING_SSAO_PREPASS_FLAG				4
#define USE_PROBE_IRRADIANCE_FLAG			8
#define USE_PROBE_GRID_FLAG					16
#define USE_PROBE_VISIBILITY_FLAG			32
#define DOING_PROBE_CAPTURE_FLAG			64
#define ALPHA_TO_COVERAGE_ENABLED_FLAG		128
#define DRAW_WATER_FLAG						256


#define OVERLAY_HAVE_TEXTURE_FLAG			1
#define OVERLAY_TARGET_IS_NONLINEAR_FLAG	2
#define OVERLAY_SHOW_JUST_TEX_RGB_FLAG		4
#define OVERLAY_SHOW_JUST_TEX_W_FLAG		8



// Needs to match definition in common_vert_structures.glsl
#define OB_AND_MAT_INDICES_STRIDE			3


// Alpha punch-through is only needed on web.
#if EMSCRIPTEN
#define ALPHA_PUNCH_THROUGH_SUPPORT			1
#else
#define ALPHA_PUNCH_THROUGH_SUPPORT			0
#endif


static const size_t max_num_joint_matrices_per_ob = 256; // Max num joint matrices per object.


static const bool draw_aurora = true;

#if EMSCRIPTEN
const bool time_individual_passes = false; // Chrome doesn't support timestamp queries (https://codereview.chromium.org/1800383002), so we have to use an elapsed timer, which doesn't nest, so we cant time individual passes as well.
#else
const bool time_individual_passes = true;
#endif


// 'Standard' textures will be bound to standard texture units, for example FBM texture will always be bound to texture unit 6.
// We won't use texture unit index 0, that will be a scratch index which will get overwritten when creating new textures (which calls glBindTexture()) etc.
enum TextureUnitIndices
{
	DEPTH_TEX_TEXTURE_UNIT_INDEX = 1,
	STATIC_DEPTH_TEX_TEXTURE_UNIT_INDEX,

	COSINE_ENV_TEXTURE_UNIT_INDEX,
	PROBE_IRRADIANCE_TEXTURE_UNIT_INDEX,
	SPECULAR_ENV_TEXTURE_UNIT_INDEX,
	BLUE_NOISE_TEXTURE_UNIT_INDEX,
	FBM_TEXTURE_UNIT_INDEX,

	DIFFUSE_TEXTURE_UNIT_INDEX, // The phong texture units, from DIFFUSE_TEXTURE_UNIT_INDEX to COMBINED_ARRAY_TEXTURE_UNIT_INDEX, need to be contiguous, see bindTexturesForPhongProg().
	LIGHTMAP_TEXTURE_UNIT_INDEX,
	BACKFACE_ALBEDO_TEXTURE_UNIT_INDEX,
	TRANSMISSION_TEXTURE_UNIT_INDEX,
	METALLIC_ROUGHNESS_TEXTURE_UNIT_INDEX,
	EMISSION_TEXTURE_UNIT_INDEX,
	NORMAL_MAP_TEXTURE_UNIT_INDEX,
	COMBINED_ARRAY_TEXTURE_UNIT_INDEX,

	MAIN_COLOUR_COPY_TEXTURE_UNIT_INDEX,
	MAIN_NORMAL_COPY_TEXTURE_UNIT_INDEX,
	MAIN_DEPTH_COPY_TEXTURE_UNIT_INDEX,

	CIRRUS_TEX_TEXTURE_UNIT_INDEX,
	CAUSTIC_TEXTURE_UNIT_INDEX, // A GL_TEXTURE_2D_ARRAY holding all the caustic animation frames.

	CLOUD_ENV_TEXTURE_UNIT_INDEX,    // Directional map of the clouds, read by reflective materials.

	DETAIL_1_TEXTURE_UNIT_INDEX,
	DETAIL_2_TEXTURE_UNIT_INDEX,
	DETAIL_3_TEXTURE_UNIT_INDEX,
	DETAIL_3_NORMAL_MAP_TEXTURE_UNIT_INDEX,

	AURORA_TEXTURE_UNIT_INDEX,
	//SNOW_ICE_NORMAL_MAP_TEXTURE_UNIT_INDEX

	SSAO_TEXTURE_UNIT_INDEX,
	SSAO_SPECULAR_TEXTURE_UNIT_INDEX,
	PREPASS_COLOUR_TEXTURE_UNIT_INDEX,
	PREPASS_NORMAL_TEXTURE_UNIT_INDEX,
	PREPASS_DEPTH_TEXTURE_UNIT_INDEX,

	// Units only used when settings.volumetric_clouds_support is set.  These come last so that the units above fit in the
	// 32 texture units that WebGL 2 guarantees, as the web client doesn't support volumetric clouds.
	CLOUD_SHAPE_TEXTURE_UNIT_INDEX,  // GL_TEXTURE_3D volumes, see CloudNoise.h.
	CLOUD_DETAIL_TEXTURE_UNIT_INDEX,
	CLOUD_TEXTURE_UNIT_INDEX         // Half-res output of the cloud raymarch, read by the composite pass.
};

static_assert(COMBINED_ARRAY_TEXTURE_UNIT_INDEX - DIFFUSE_TEXTURE_UNIT_INDEX + 1 == OpenGLEngine::NUM_PHONG_TEXTURE_UNITS);
static_assert(PREPASS_DEPTH_TEXTURE_UNIT_INDEX < 32); // GL_MAX_COMBINED_TEXTURE_IMAGE_UNITS is only required to be at least 32 in WebGL 2.


// Binds texture to specified texture unit.  Doesn't reset active texture unit back to zero.
static inline void bindTextureToTextureUnitRaw(const OpenGLTexture& texture, int texture_unit_index)
{
	glActiveTexture(GL_TEXTURE0 + texture_unit_index); // Specifies which texture unit to make active
	glBindTexture(/*target=*/texture.getTextureTarget(), /*texture=*/texture.texture_handle);
}


static inline void bindTextureToTextureUnit(const OpenGLTexture& texture, int texture_unit_index)
{
	glActiveTexture(GL_TEXTURE0 + texture_unit_index); // Specifies which texture unit to make active
	glBindTexture(/*target=*/texture.getTextureTarget(), /*texture=*/texture.texture_handle);
	glActiveTexture(GL_TEXTURE0); // Change the active texture unit index back to zero, so we don't accidentally change the binding when creating new textures etc.
}


static inline uint32 indexTypeSizeBytes(GLenum index_type)
{
	if(index_type == GL_UNSIGNED_INT)
		return 4;
	else if(index_type == GL_UNSIGNED_SHORT)
		return 2;
	else
	{
		assert(index_type == GL_UNSIGNED_BYTE);
		return 1;
	}
}


static inline uint32 indexTypeLog2SizeBytes(GLenum index_type)
{
	return Maths::intLogBase2(indexTypeSizeBytes(index_type));
}


// For grouping OpenGL API calls into groups in RenderDoc.
class DebugGroup
{
public:
	DebugGroup(const char* name)
	{
#if BUILD_TESTS && !defined(EMSCRIPTEN) && !defined(__APPLE__)
		glPushDebugGroup(GL_DEBUG_SOURCE_APPLICATION, /*id=*/0, /*length=*/(GLsizei)std::strlen(name), name);
#endif
	}

	~DebugGroup()
	{
#if BUILD_TESTS && !defined(EMSCRIPTEN) && !defined(__APPLE__)
		glPopDebugGroup();
#endif
	}
};


GLObject::GLObject() noexcept
	: object_type(0), line_width(1.f), random_num(0), current_anim_i(0), next_anim_i(-1), transition_start_time(-2), transition_end_time(-1), use_time_offset(0),
	num_instances_to_draw(0), always_visible(false), draw_to_mask_map(false)/*, allocator(NULL)*/, refcount(0), per_ob_vert_data_index(-1), joint_matrices_block(NULL), joint_matrices_base_index(-1), morph_start_dist(0), morph_end_dist(0),
	depth_draw_depth_bias(0), ob_to_world_matrix_determinant(1.f)
{
	for(int i=0; i<MAX_NUM_LIGHT_INDICES; ++i)
		light_indices[i] = -1;

	// Denormalised mesh data:
	vao = NULL;
	vert_vbo = NULL;
	index_vbo = NULL;
	index_type_and_log2_size = 0;
	instance_matrix_vbo_name = 0;
	instance_vbo_stride_B = (uint32)sizeof(Matrix4f);
	indices_vbo_handle_offset = 0;
	vbo_handle_base_vertex = 0;
}


GLObject::~GLObject()
{}


void doDestroyGLOb(GLObject* ob)
{
	/*if(ob->allocator)
	{
		glare::PoolAllocator* allocator = ob->allocator;
		const int allocation_index = ob->allocation_index; // Copy allocation_index into a local variable before we destroy the object.
		ob->~GLObject(); // Call destructor
		allocator->free(allocation_index); // Free memory
	}
	else*/
		delete ob;
}


void GLObject::enableInstancing(VertexBufferAllocator& /*vert_allocator*/, const void* instance_matrix_data, size_t instance_matrix_data_size)
{
	VBORef new_instance_matrix_vbo = new VBO(instance_matrix_data, instance_matrix_data_size, GL_ARRAY_BUFFER, GL_DYNAMIC_DRAW);

	//instance_matrix_vbo_handle = allocator.allocate(instance_matrix_data, instance_matrix_data_size
	instance_matrix_vbo = new_instance_matrix_vbo;
	num_instances_to_draw = (int)(new_instance_matrix_vbo->getSize() / sizeof(Matrix4f));

	// Make sure instance matrix attributes use the instance_matrix_vbo.

	VertexSpec vertex_spec = mesh_data->vertex_spec;

	for(size_t i = 5; i < myMin<size_t>(9, vertex_spec.attributes.size()); ++i) // For each instance matrix attribute:
	{
		if(vertex_spec.attributes[i].instancing)
		{
			vertex_spec.attributes[i].vbo = new_instance_matrix_vbo;
			vertex_spec.attributes[i].enabled = true;
		}
	}

#if DO_INDIVIDUAL_VAO_ALLOC
	// Old style VAO that binds vertex buffer and indices buffer into it.
	this->vert_vao = new VAO(mesh_data->vbo_handle.vbo, mesh_data->indices_vbo_handle.index_vbo, vertex_spec);
#else
	this->vert_vao = new VAO(vertex_spec);
#endif
}


size_t GLMemUsage::totalCPUUsage() const
{
	return texture_cpu_usage + geom_cpu_usage;
}


size_t GLMemUsage::totalGPUUsage() const
{
	return texture_gpu_usage + geom_gpu_usage;
}


void GLMemUsage::operator += (const GLMemUsage& other)
{
	texture_cpu_usage += other.texture_cpu_usage;
	texture_gpu_usage += other.texture_gpu_usage;
	geom_cpu_usage += other.geom_cpu_usage;
	geom_gpu_usage += other.geom_gpu_usage;
}


OverlayObject::OverlayObject()
:	ob_to_world_matrix(Matrix4f::uniformScaleMatrix(0.f))
{
	material.albedo_linear_rgb = Colour3f(1.f);
	clip_region = Rect2f(Vec2f(-100.f), Vec2f(100.f));
	draw = true;
}


OpenGLScene::OpenGLScene(OpenGLEngine& engine)
:	light_grid(/*cell_w=*/64.0, /*num buckets=*/1024, /*expected_num_items_per_bucket=*/4, /*empty key=*/NULL),
	overlay_world_to_camera_space_matrix(Matrix4f::identity()),
	collect_stats(true),
	draw_overlay_objects(true),
	frame_num(0),
	loaded_maps_for_sun_dir(false),
	shadow_mapping_frame_num(0),
	terrain_z_query_handler(nullptr)
{
	viewport_w = viewport_h = 0;
	max_draw_dist = 1000;
	near_draw_dist = 0.22f;
	render_aspect_ratio = 1;
	lens_shift_up_distance = 0;
	lens_shift_right_distance = 0;
	camera_type = OpenGLScene::CameraType_Perspective;
	background_colour = Colour3f(0.1f);
	use_z_up = true;
	bloom_strength = 0;
	wind_strength = 1.f;
	water_level_z = 0.f;
	water_turbidity = 0.2f;
	dof_blur_strength = 0.f;
	dof_blur_focus_distance = 1.0f;
	exposure_factor = 1.0f;
	saturation_multiplier = 1.0f;
	grass_pusher_sphere_pos = Vec4f(-1.0e10, -1.0e10, -1.0e10, 1);
	enable_shadow_mapping = true;
	draw_water = true;
	draw_aurora = false;
	render_to_main_render_framebuffer = engine.settings.render_to_offscreen_renderbuffers;
	cloud_shadows = true;
	draw_volumetric_clouds = true;

	sun_dir = normalise(Vec4f(0.2f,0.2f,1,0));
	sun_phi = std::atan2(sun_dir[1], sun_dir[0]);

	// From AtmosphereMedium::AtmosphereMedium() (air_scattering_coeff_spectrum) in Indigo source.
	air_scattering_coeffs = Vec4f(0.000008057856f, 0.000011481005f, 0.000026190464f, 0);


	env_ob = engine.allocateObject();
	env_ob->ob_to_world_matrix = Matrix4f::identity();
	env_ob->ob_to_world_normal_matrix = Matrix4f::identity();
	env_ob->materials.resize(1);
	env_ob->mesh_data = engine.getSphereMeshData();

	fog_settings.layer_0_A = 0;
	fog_settings.layer_0_B = 1;
	fog_settings.layer_1_A = 0;
	fog_settings.layer_1_B = 1;
}


OpenGLScene::~OpenGLScene()
{
	if(!overlay_objects.empty())
	{
		conPrint("Warning: " + toString(overlay_objects.size()) + " overlay objects still in OpenGLScene upon scene destruction.");
		assert(0);
	}
}


// For debugging
std::string BatchDrawInfo::keyDescription() const
{
	return 
		"prog: "              + toString((key >> BATCHDRAWINFO_PROGRAM_INDEX_BIT_INDEX) & 255u) + 
		", vao: "             + toString((key >> BATCHDRAWINFO_VAO_ID_BIT_INDEX) & 511u) + 
		", index_type_bits: " + toString((key >> 0) & 0x3)
		;
}


#if !defined(OSX) && !defined(EMSCRIPTEN)

static void 
#ifdef _WIN32
// NOTE: not sure what this should be on non-windows platforms.  APIENTRY does not seem to be defined with GCC on Linux 64.
APIENTRY 
#endif
myMessageCallback(GLenum /*source*/, GLenum type, GLuint /*id*/, GLenum severity, GLsizei /*length*/, const GLchar* message, const void* userParam) 
{
	if(severity != GL_DEBUG_SEVERITY_NOTIFICATION && !StringUtils::containsString(message, "recompiled")) // Don't print out notifications by default.
	{
		// See https://www.opengl.org/sdk/docs/man/html/glDebugMessageControl.xhtml

		std::string typestr;
		switch(type)
		{
		case GL_DEBUG_TYPE_ERROR: typestr = "Error"; break;
		case GL_DEBUG_TYPE_DEPRECATED_BEHAVIOR: typestr = "Deprecated Behaviour"; break;
		case GL_DEBUG_TYPE_UNDEFINED_BEHAVIOR: typestr = "Undefined Behaviour"; break;
		case GL_DEBUG_TYPE_PORTABILITY: typestr = "Portability"; break;
		case GL_DEBUG_TYPE_PERFORMANCE: typestr = "Performance"; break;
		case GL_DEBUG_TYPE_MARKER: typestr = "Marker"; break;
		case GL_DEBUG_TYPE_PUSH_GROUP: typestr = "Push group"; break;
		case GL_DEBUG_TYPE_POP_GROUP: typestr = "Pop group"; break;
		case GL_DEBUG_TYPE_OTHER: typestr = "Other"; break;
		default: typestr = "Unknown"; break;
		}

		std::string severitystr;
		switch(severity)
		{
		case GL_DEBUG_SEVERITY_LOW: severitystr = "low"; break;
		case GL_DEBUG_SEVERITY_MEDIUM: severitystr = "medium"; break;
		case GL_DEBUG_SEVERITY_HIGH : severitystr = "high"; break;
		case GL_DEBUG_SEVERITY_NOTIFICATION : severitystr = "notification"; break;
		case GL_DONT_CARE: severitystr = "Don't care"; break;
		default: severitystr = "Unknown"; break;
		}

		conPrint("==============================================================");
		conPrint("OpenGL msg, severity: " + severitystr + ", type: " + typestr + ":");
		conPrint(std::string(message));
		conPrint("==============================================================");

		OpenGLEngine* engine = (OpenGLEngine*)userParam;
		if(engine && engine->print_output)
			engine->print_output->print("OpenGL Engine: severity: " + severitystr + ", type: " + typestr + ", message: " + message);
	}
}

#endif // !defined(OSX)


OpenGLEngine::OpenGLEngine(const OpenGLEngineSettings& settings_)
:	init_succeeded(false),
	settings(settings_),
	draw_wireframes(false),
	current_time(0.f),
	texture_server(NULL),
	outline_colour(0.43f, 0.72f, 0.95f, 1.0),
	outline_width_px(3.0f),
	last_num_obs_in_frustum(0),
	last_num_alpha_test_batches(0),
	last_num_splat_clouds_drawn(0),
	last_num_splats_drawn(0),
	print_output(NULL),
	tex_CPU_mem_usage(0),
	tex_GPU_mem_usage(0),
	last_anim_update_duration(0),
	last_draw_CPU_time(0),
	last_fps(0),
	query_profiling_enabled(false),
	num_frames_since_fps_timer_reset(0),
	last_num_prog_changes(0),
	last_num_batches_bound(0),
	last_num_vao_binds(0),
	last_num_vbo_binds(0),
	last_num_index_buf_binds(0),
	last_num_indices_drawn(0),
	last_num_face_culling_changes(0),
	num_index_buf_binds(0),
	depth_draw_last_num_prog_changes(0),
	depth_draw_last_num_face_culling_changes(0),
	depth_draw_last_num_batches_bound(0),
	depth_draw_last_num_vao_binds(0),
	depth_draw_last_num_vbo_binds(0),
	depth_draw_last_num_indices_drawn(0),
	last_total_draw_GPU_time(0),
	next_gpu_section(0),
	last_gpu_section_times(),
	cpu_section_begin_time(0),
	last_cpu_section_times(),
#if !MULTIPLE_PHONG_UNIFORM_BUFS_SUPPORT
	last_phong_uniforms_valid(false),
#endif
	bound_phong_textures(), // Value-initialises the array, so all entries are NULL.
	num_phong_uniform_buf_updates(0),
	num_phong_uniform_buf_updates_skipped(0),
	num_phong_texture_sets_bound(0),
	num_phong_texture_sets_already_bound(0),
	count_opaque_frag_invocations(false),
	opaque_frag_invocations_query(0),
	opaque_frag_invocations_query_pending(false),
	last_num_opaque_frag_invocations(0),
	main_depth_copy_up_to_date(false),
	last_num_animated_obs_processed(0),
	last_num_decal_batches_drawn(0),
	next_program_index(0),
	use_bindless_textures(false),
	use_multi_draw_indirect(false),
	use_ob_and_mat_data_gpu_resident(false),
	ob_data_gpu_resident(false),
	use_reverse_z(true),
	use_scatter_shader(false),
	use_probe_irradiance(true),
	use_probe_grid(true),
	use_probe_visibility(true),
	probe_updates_enabled(true),
	max_probe_captures_per_frame(2),
	draw_probe_debug_spheres(false),
	probe_debug_sphere_pos_radius_location(-1),
	probe_debug_probe_index_location(-1),
	probe_bake_source_cube_tex_location(-1),
	probe_bake_tile_origin_location(-1),
	probe_bake_env_phi_location(-1),
	probe_convolve_capture_tex_location(-1),
	probe_convolve_capture_depth_tex_location(-1),
	probe_convolve_tile_origin_location(-1),
	probe_convolve_depth_mode_location(-1),
	probe_convolve_near_clip_location(-1),
	probe_convolve_max_dist_location(-1),
	global_sky_probe_needs_bake(false),
	//object_pool_allocator(sizeof(GLObject), /*alignment=*/16, /*block capacity=*/1024),
	running_in_renderdoc(false),
	add_debug_obs(false),
	async_texture_loader(NULL),
	current_bound_phong_uniform_buf_ob_index(0),
	num_draw_commands(0),
	reload_shaders_callback(nullptr),
	binding_point_layout_qualifier_support(false)
{
	current_index_type = 0;
	current_bound_prog = NULL;
	current_bound_prog_index = std::numeric_limits<uint32>::max();
	current_bound_VAO = NULL;
	current_uniforms_ob = NULL;

	current_scene = new OpenGLScene(*this);
	scenes.insert(current_scene);

	max_tex_CPU_mem_usage = settings.max_tex_CPU_mem_usage;
	max_tex_GPU_mem_usage = settings.max_tex_GPU_mem_usage;

	vert_buf_allocator = new VertexBufferAllocator(settings.use_grouped_vbo_allocator);

	animated_objects_task_group = new glare::TaskGroup();

	// Doesn't touch OpenGL, and doesn't build its shaders until the first splat cloud is registered with it, so an
	// engine that never renders one pays essentially nothing for this.
	splat_renderer.set(new GaussianSplatRenderer(*this));

	// Likewise doesn't touch OpenGL, and builds nothing until the first emitter is registered.
	particle_renderer.set(new ParticleRenderer(*this));

	ssr_blur_pyramid.set(new SSRBlurPyramid());

	initial_thread_id = PlatformUtils::getCurrentThreadID();
}


OpenGLEngine::~OpenGLEngine()
{
	for(size_t i=0; i<texture_debug_preview_overlay_obs.size(); ++i)
		removeOverlayObject(texture_debug_preview_overlay_obs[i]);
	texture_debug_preview_overlay_obs.clear();

	if(large_debug_overlay_ob)
		removeOverlayObject(large_debug_overlay_ob);
	large_debug_overlay_ob = nullptr;

	if(crosshair_overlay_ob)
		removeOverlayObject(crosshair_overlay_ob);
	crosshair_overlay_ob = nullptr;

	if(async_texture_loader)
	{
		for(size_t i=0; i<loading_handles.size(); ++i)
			async_texture_loader->cancelLoadingTexture(loading_handles[i]);
	}

	// Destroy textures now, since they may use texture views
	fbm_tex = NULL;
	for(size_t i=0; i<staticArrayNumElems(detail_tex); ++i)
		detail_tex[i] = NULL;
	for(size_t i=0; i<staticArrayNumElems(detail_heightmap); ++i)
		detail_heightmap[i] = NULL;
	blue_noise_tex = NULL;
	noise_tex = NULL;
	cirrus_tex = NULL;
	aurora_tex = NULL;
	//snow_ice_normal_map = NULL;

	water_caustics_texture = NULL;

	for(size_t i=0; i<debug_draw_obs.size(); ++i)
		removeObject(debug_draw_obs[i]);
	debug_draw_obs.clear();


	// The textures may outlast the OpenGLEngine, so null out the pointer to the opengl engine and set inserted_into_opengl_textures = false.
	for(auto it = opengl_textures.begin(); it != opengl_textures.end(); ++it)
	{
		OpenGLTexture* tex = it->second.value.ptr();
		if(tex->allocated_tex_view_info.texture_handle == 0) // Don't null out m_opengl_engine if we allocated a texture view from the opengl engine, is needed for freeing texture view
		{
			tex->inserted_into_opengl_textures = false;
			tex->m_opengl_engine = NULL;
		}
	}
	opengl_textures.clear();

	// Free mesh data before we free the vertex allocator.
	current_scene = NULL;
	scenes.clear();

	clear_buf_overlay_ob = NULL;
	outline_quad_meshdata = NULL;

	debug_arrow_ob = NULL;
	debug_sphere_ob = NULL;
	debug_joint_obs.clear();

	line_meshdata = NULL;
	sphere_meshdata = NULL;
	arrow_meshdata = NULL;
	cube_meshdata = NULL;
	unit_quad_meshdata = NULL;
	cylinder_meshdata = NULL;
	sprite_quad_meshdata = NULL;

	// Free texture_names
	glDeleteTextures((GLsizei)texture_names.size(), texture_names.data());

	if(opaque_frag_invocations_query != 0)
		glDeleteQueries(1, &opaque_frag_invocations_query);

	// Update the message callback userParam to be NULL, since 'this' is being destroyed.
#if !defined(OSX) && !defined(EMSCRIPTEN)
	glDebugMessageCallback(myMessageCallback, NULL);
#endif
}


static const Vec4f FORWARDS_OS_Z_UP(0, 1, 0, 0); // Forwards in local camera (object) space.
static const Vec4f UP_OS_Z_UP(0, 0, 1, 0);
static const Vec4f RIGHT_OS_Z_UP(1, 0, 0, 0);


static const Vec4f FORWARDS_OS_Y_UP(0, 0, -1, 0); // Forwards in local camera (object) space.
static const Vec4f UP_OS_Y_UP(0, 1, 0, 0);
static const Vec4f RIGHT_OS_Y_UP(1, 0, 0, 0);


void OpenGLScene::setPerspectiveCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float lens_sensor_dist_, float render_aspect_ratio_, float lens_shift_up_distance_,
	float lens_shift_right_distance_, float viewport_aspect_ratio)
{
	camera_type = OpenGLScene::CameraType_Perspective;

	this->world_to_camera_space_matrix = world_to_camera_space_matrix_;
	this->lens_sensor_dist = lens_sensor_dist_;
	this->render_aspect_ratio = render_aspect_ratio_;
	this->lens_shift_up_distance = lens_shift_up_distance_;
	this->lens_shift_right_distance = lens_shift_right_distance_;

	if(viewport_aspect_ratio > render_aspect_ratio) // if viewport has a wider aspect ratio than the render:
	{
		use_sensor_height = sensor_width_ / render_aspect_ratio; // Keep vertical field of view the same
		use_sensor_width = use_sensor_height * viewport_aspect_ratio; // enlarge horizontal field of view as needed
	}
	else
	{
		use_sensor_width = sensor_width_; // Keep horizontal field of view the same
		use_sensor_height = sensor_width_ / viewport_aspect_ratio; // Enlarge vertical field of view as needed
	}


	// Make clipping planes
	const Vec4f lens_center(lens_shift_right_distance, 0, lens_shift_up_distance, 1);
	const Vec4f sensor_center(0, -lens_sensor_dist, 0, 1);

	const Vec4f forwards_os    = this->use_z_up ? FORWARDS_OS_Z_UP : FORWARDS_OS_Y_UP;
	const Vec4f up_os          = this->use_z_up ? UP_OS_Z_UP : UP_OS_Y_UP;
	const Vec4f right_os       = this->use_z_up ? RIGHT_OS_Z_UP : RIGHT_OS_Y_UP;

	const Vec4f sensor_bottom = (sensor_center - up_os    * (use_sensor_height * 0.5f));
	const Vec4f sensor_top    = (sensor_center + up_os    * (use_sensor_height * 0.5f));
	const Vec4f sensor_left   = (sensor_center - right_os * (use_sensor_width  * 0.5f));
	const Vec4f sensor_right  = (sensor_center + right_os * (use_sensor_width  * 0.5f));

	Planef planes_cs[5]; // Clipping planes in camera space

	// We won't bother with a culling plane at the near clip plane, since the near draw distance is so close to zero, so it's unlikely to cull any objects.

	planes_cs[0] = Planef(
		Vec4f(0,0,0,1) + forwards_os * this->max_draw_dist, // pos.
		forwards_os // normal
	); // far clip plane of frustum

	const Vec4f left_normal = normalise(crossProduct(up_os, lens_center - sensor_right));
	planes_cs[1] = Planef(
		lens_center,
		left_normal
	); // left

	const Vec4f right_normal = normalise(crossProduct(lens_center - sensor_left, up_os));
	planes_cs[2] = Planef(
		lens_center,
		right_normal
	); // right

	const Vec4f bottom_normal = normalise(crossProduct(lens_center - sensor_top, right_os));
	planes_cs[3] = Planef(
		lens_center,
		bottom_normal
	); // bottom

	const Vec4f top_normal = normalise(crossProduct(right_os, lens_center - sensor_bottom));
	planes_cs[4] = Planef(
		lens_center,
		top_normal
	); // top

	// Transform clipping planes to world space
	world_to_camera_space_matrix.getInverseForAffine3Matrix(this->cam_to_world);

	for(int i=0; i<5; ++i)
	{
		// Get point on plane and plane normal in Camera space.
		const Vec4f plane_point_cs = planes_cs[i].getPointOnPlane();

		const Vec4f plane_normal_cs = planes_cs[i].getNormal();

		// Transform from camera space -> world space, then world space -> object space.
		const Vec4f plane_point_ws = cam_to_world * plane_point_cs;
		const Vec4f normal_ws = normalise(cam_to_world * plane_normal_cs);

		frustum_clip_planes[i] = Planef(plane_point_ws, normal_ws);
	}

	this->num_frustum_clip_planes = 5;


	// Calculate frustum verts
	Vec4f verts_cs[5];
	const float shift_up_d    = lens_shift_up_distance    * (max_draw_dist / lens_sensor_dist); // distance verts at far end of frustum are shifted up
	const float shift_right_d = lens_shift_right_distance * (max_draw_dist / lens_sensor_dist); // distance verts at far end of frustum are shifted right

	const float d_w = use_sensor_width  * max_draw_dist / (2 * lens_sensor_dist);
	const float d_h = use_sensor_height * max_draw_dist / (2 * lens_sensor_dist);

	verts_cs[0] = lens_center;
	verts_cs[1] = lens_center + forwards_os * max_draw_dist + right_os * (-d_w + shift_right_d) + up_os * (-d_h + shift_up_d); // bottom left
	verts_cs[2] = lens_center + forwards_os * max_draw_dist + right_os * ( d_w + shift_right_d) + up_os * (-d_h + shift_up_d); // bottom right
	verts_cs[3] = lens_center + forwards_os * max_draw_dist + right_os * ( d_w + shift_right_d) + up_os * ( d_h + shift_up_d); // top right
	verts_cs[4] = lens_center + forwards_os * max_draw_dist + right_os * (-d_w + shift_right_d) + up_os * ( d_h + shift_up_d); // top left

	frustum_aabb = js::AABBox::emptyAABBox();
	for(int i=0; i<5; ++i)
	{
		assert(verts_cs[i][3] == 1.f);
		const Vec4f frustum_vert_ws = cam_to_world * verts_cs[i];
		//conPrint("frustum_verts " + toString(i) + ": " + frustum_verts[i].toString());
		frustum_aabb.enlargeToHoldPoint(frustum_vert_ws);
	}
}


void OpenGLEngine::setPerspectiveCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float lens_sensor_dist_, float render_aspect_ratio_, float lens_shift_up_distance_,
	float lens_shift_right_distance_)
{
	current_scene->setPerspectiveCameraTransform(world_to_camera_space_matrix_, sensor_width_, lens_sensor_dist_, render_aspect_ratio_, lens_shift_up_distance_, lens_shift_right_distance_, this->getViewPortAspectRatio());
}


// Calculate the corner vertices of a slice of the view frustum, where the slice is defined by near and far distances from the camera.
void OpenGLScene::calcCamFrustumVerts(float near_dist, float far_dist, Vec4f* verts_out) const
{
	const Vec4f lens_center_cs(lens_shift_right_distance, 0, lens_shift_up_distance, 1);
	const Vec4f lens_center_ws = cam_to_world * lens_center_cs;

	const Vec4f forwards_os    = this->use_z_up ? FORWARDS_OS_Z_UP : FORWARDS_OS_Y_UP;
	const Vec4f up_os          = this->use_z_up ? UP_OS_Z_UP : UP_OS_Y_UP;
	const Vec4f right_os       = this->use_z_up ? RIGHT_OS_Z_UP : RIGHT_OS_Y_UP;

	const Vec4f forwards_ws = cam_to_world * forwards_os;
	const Vec4f up_ws = cam_to_world * up_os;
	const Vec4f right_ws = cam_to_world * right_os;

	if(camera_type == OpenGLScene::CameraType_Identity)
	{
		verts_out[0] = Vec4f(-1,-1,-1,1);
		verts_out[1] = Vec4f( 1,-1,-1,1);
		verts_out[2] = Vec4f( 1,-1, 1,1);
		verts_out[3] = Vec4f(-1,-1, 1,1);
		verts_out[4] = Vec4f(-1, 1,-1,1);
		verts_out[5] = Vec4f( 1, 1,-1,1);
		verts_out[6] = Vec4f( 1, 1, 1,1);
		verts_out[7] = Vec4f(-1, 1, 1,1);
	}
	else if(camera_type == OpenGLScene::CameraType_Perspective)
	{
		// Calculate frustum verts
		const float shift_up_d    = lens_shift_up_distance    / lens_sensor_dist; // distance verts at far end of frustum are shifted up
		const float shift_right_d = lens_shift_right_distance / lens_sensor_dist; // distance verts at far end of frustum are shifted up

		const float d_w = use_sensor_width  / (2 * lens_sensor_dist);
		const float d_h = use_sensor_height / (2 * lens_sensor_dist);

		// Verts on near plane
		verts_out[0] = lens_center_ws + forwards_ws * near_dist + right_ws * (-d_w + shift_right_d) * near_dist + up_ws * (-d_h + shift_up_d) * near_dist; // bottom left
		verts_out[1] = lens_center_ws + forwards_ws * near_dist + right_ws * ( d_w + shift_right_d) * near_dist + up_ws * (-d_h + shift_up_d) * near_dist; // bottom right
		verts_out[2] = lens_center_ws + forwards_ws * near_dist + right_ws * ( d_w + shift_right_d) * near_dist + up_ws * ( d_h + shift_up_d) * near_dist; // top right
		verts_out[3] = lens_center_ws + forwards_ws * near_dist + right_ws * (-d_w + shift_right_d) * near_dist + up_ws * ( d_h + shift_up_d) * near_dist; // top left

		// Verts on far plane
		verts_out[4] = lens_center_ws + forwards_ws * far_dist + right_ws * (-d_w + shift_right_d) * far_dist + up_ws * (-d_h + shift_up_d) * far_dist; // bottom left
		verts_out[5] = lens_center_ws + forwards_ws * far_dist + right_ws * ( d_w + shift_right_d) * far_dist + up_ws * (-d_h + shift_up_d) * far_dist; // bottom right
		verts_out[6] = lens_center_ws + forwards_ws * far_dist + right_ws * ( d_w + shift_right_d) * far_dist + up_ws * ( d_h + shift_up_d) * far_dist; // top right
		verts_out[7] = lens_center_ws + forwards_ws * far_dist + right_ws * (-d_w + shift_right_d) * far_dist + up_ws * ( d_h + shift_up_d) * far_dist; // top left
	}
	else if(camera_type == OpenGLScene::CameraType_Orthographic || camera_type == OpenGLScene::CameraType_DiagonalOrthographic)
	{
		const float d_w = use_sensor_width  / 2;
		const float d_h = use_sensor_height / 2;

		// Verts on near plane
		verts_out[0] = lens_center_ws + forwards_ws * near_dist + right_ws * -d_w + up_ws * -d_h; // bottom left
		verts_out[1] = lens_center_ws + forwards_ws * near_dist + right_ws *  d_w + up_ws * -d_h; // bottom right
		verts_out[2] = lens_center_ws + forwards_ws * near_dist + right_ws *  d_w + up_ws *  d_h; // top right
		verts_out[3] = lens_center_ws + forwards_ws * near_dist + right_ws * -d_w + up_ws *  d_h; // top left

		verts_out[4] = lens_center_ws + forwards_ws * far_dist  + right_ws * -d_w + up_ws * -d_h; // bottom left
		verts_out[5] = lens_center_ws + forwards_ws * far_dist  + right_ws *  d_w + up_ws * -d_h; // bottom right
		verts_out[6] = lens_center_ws + forwards_ws * far_dist  + right_ws *  d_w + up_ws *  d_h; // top right
		verts_out[7] = lens_center_ws + forwards_ws * far_dist  + right_ws * -d_w + up_ws *  d_h; // top left
	}
	else
	{
		assert(0);
	}
}


void OpenGLEngine::calcCamFrustumVerts(float near_dist, float far_dist, Vec4f* verts_out) const
{
	current_scene->calcCamFrustumVerts(near_dist, far_dist, verts_out);
}


void OpenGLScene::setOrthoCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float render_aspect_ratio_, float lens_shift_up_distance_,
	float lens_shift_right_distance_, float viewport_aspect_ratio)
{
	camera_type = CameraType_Orthographic;

	this->world_to_camera_space_matrix = world_to_camera_space_matrix_;
	this->lens_sensor_dist = 1.f;
	this->render_aspect_ratio = render_aspect_ratio_;
	this->lens_shift_up_distance = lens_shift_up_distance_;
	this->lens_shift_right_distance = lens_shift_right_distance_;

	if(viewport_aspect_ratio > render_aspect_ratio) // if viewport has a wider aspect ratio than the render:
	{
		use_sensor_height = sensor_width_ / render_aspect_ratio; // Keep vertical field of view the same
		use_sensor_width = use_sensor_height * viewport_aspect_ratio; // enlarge horizontal field of view as needed
	}
	else
	{
		use_sensor_width = sensor_width_; // Keep horizontal field of view the same
		use_sensor_height = sensor_width_ / viewport_aspect_ratio; // Enlarge vertical field of view as needed
	}


	// Make camera view volume clipping planes
	const Vec4f lens_center(lens_shift_right_distance, 0, lens_shift_up_distance, 1);

	Planef planes_cs[6]; // Clipping planes in camera space

	const Vec4f forwards_os    = this->use_z_up ? FORWARDS_OS_Z_UP : FORWARDS_OS_Y_UP;
	const Vec4f up_os          = this->use_z_up ? UP_OS_Z_UP : UP_OS_Y_UP;
	const Vec4f right_os       = this->use_z_up ? RIGHT_OS_Z_UP : RIGHT_OS_Y_UP;

	planes_cs[0] = Planef(
		Vec4f(0,0,0,1), // pos.
		-forwards_os // normal
	); // near clip plane of frustum

	planes_cs[1] = Planef(
		Vec4f(0, 0, 0, 1) + forwards_os * this->max_draw_dist, // pos.
		forwards_os // normal
	); // far clip plane of frustum

	const Vec4f left_normal = -right_os;
	planes_cs[2] = Planef(
		lens_center + left_normal * use_sensor_width/2,
		left_normal
	); // left

	const Vec4f right_normal = right_os;
	planes_cs[3] = Planef(
		lens_center + right_normal * use_sensor_width/2,
		right_normal
	); // right

	const Vec4f bottom_normal = -up_os;
	planes_cs[4] = Planef(
		lens_center + bottom_normal * use_sensor_height/2,
		bottom_normal
	); // bottom

	const Vec4f top_normal = up_os;
	planes_cs[5] = Planef(
		lens_center + top_normal * use_sensor_height/2,
		top_normal
	); // top
	
	// Transform clipping planes to world space
	world_to_camera_space_matrix.getInverseForAffine3Matrix(this->cam_to_world);
	
	for(int i=0; i<6; ++i)
	{
		// Get point on plane and plane normal in Camera space.
		const Vec4f plane_point_cs = planes_cs[i].getPointOnPlane();

		const Vec4f plane_normal_cs = planes_cs[i].getNormal();

		// Transform from camera space -> world space, then world space -> object space.
		const Vec4f plane_point_ws = cam_to_world * plane_point_cs;
		const Vec4f normal_ws = normalise(cam_to_world * plane_normal_cs);

		frustum_clip_planes[i] = Planef(plane_point_ws, normal_ws);
	}

	this->num_frustum_clip_planes = 6;

	// Calculate frustum verts
	Vec4f verts_cs[8];
	verts_cs[0] = lens_center                               + right_os * -use_sensor_width + up_os * -use_sensor_height; // bottom left
	verts_cs[1] = lens_center                               + right_os *  use_sensor_width + up_os * -use_sensor_height; // bottom right
	verts_cs[2] = lens_center                               + right_os *  use_sensor_width + up_os *  use_sensor_height; // top right
	verts_cs[3] = lens_center                               + right_os * -use_sensor_width + up_os *  use_sensor_height; // top left
	verts_cs[4] = lens_center + forwards_os * max_draw_dist + right_os * -use_sensor_width + up_os * -use_sensor_height; // bottom left
	verts_cs[5] = lens_center + forwards_os * max_draw_dist + right_os *  use_sensor_width + up_os * -use_sensor_height; // bottom right
	verts_cs[6] = lens_center + forwards_os * max_draw_dist + right_os *  use_sensor_width + up_os *  use_sensor_height; // top right
	verts_cs[7] = lens_center + forwards_os * max_draw_dist + right_os * -use_sensor_width + up_os *  use_sensor_height; // top left

	frustum_aabb = js::AABBox::emptyAABBox();
	for(int i=0; i<8; ++i)
	{
		assert(verts_cs[i][3] == 1.f);
		const Vec4f frustum_vert_ws = cam_to_world * verts_cs[i];
		//conPrint("frustum_verts " + toString(i) + ": " + frustum_verts[i].toString());
		frustum_aabb.enlargeToHoldPoint(frustum_vert_ws);
	}
}


void OpenGLScene::setDiagonalOrthoCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float render_aspect_ratio_, float viewport_aspect_ratio)
{
	camera_type = CameraType_DiagonalOrthographic;

	this->world_to_camera_space_matrix = world_to_camera_space_matrix_;
	this->lens_sensor_dist = 1.f;
	this->render_aspect_ratio = render_aspect_ratio_;
	this->lens_shift_up_distance = 0;
	this->lens_shift_right_distance = 0;

	if(viewport_aspect_ratio > render_aspect_ratio) // if viewport has a wider aspect ratio than the render:
	{
		use_sensor_height = sensor_width_ / render_aspect_ratio; // Keep vertical field of view the same
		use_sensor_width = use_sensor_height * viewport_aspect_ratio; // enlarge horizontal field of view as needed
	}
	else
	{
		use_sensor_width = sensor_width_; // Keep horizontal field of view the same
		use_sensor_height = sensor_width_ / viewport_aspect_ratio; // Enlarge vertical field of view as needed
	}

	//TEMP HACK: These camera clipping planes are completely wrong for diagonal ortho.  use larger values to compensate
	const float clip_sensor_width  = use_sensor_width * 2;
	const float clip_sensor_height = use_sensor_height * 2;

	// Make camera view volume clipping planes
	const Vec4f lens_center(lens_shift_right_distance, 0, lens_shift_up_distance, 1);

	Planef planes_cs[6]; // Clipping planes in camera space

	const Vec4f forwards_os    = this->use_z_up ? FORWARDS_OS_Z_UP : FORWARDS_OS_Y_UP;
	const Vec4f up_os          = this->use_z_up ? UP_OS_Z_UP : UP_OS_Y_UP;
	const Vec4f right_os       = this->use_z_up ? RIGHT_OS_Z_UP : RIGHT_OS_Y_UP;


	planes_cs[0] = Planef(
		Vec4f(0,0,0,1), // pos.
		-forwards_os // normal
	); // near clip plane of frustum

	planes_cs[1] = Planef(
		Vec4f(0, 0, 0, 1) + forwards_os * this->max_draw_dist, // pos.
		forwards_os // normal
	); // far clip plane of frustum

	const Vec4f left_normal = -right_os;
	planes_cs[2] = Planef(
		lens_center + left_normal * clip_sensor_width/2,
		left_normal
	); // left

	const Vec4f right_normal = right_os;
	planes_cs[3] = Planef(
		lens_center + right_normal * clip_sensor_width/2,
		right_normal
	); // right

	const Vec4f bottom_normal = -up_os;
	planes_cs[4] = Planef(
		lens_center + bottom_normal * clip_sensor_height/2,
		bottom_normal
	); // bottom

	const Vec4f top_normal = up_os;
	planes_cs[5] = Planef(
		lens_center + top_normal * clip_sensor_height/2,
		top_normal
	); // top

	// Transform clipping planes to world space
	world_to_camera_space_matrix.getInverseForAffine3Matrix(this->cam_to_world);

	for(int i=0; i<6; ++i)
	{
		// Get point on plane and plane normal in Camera space.
		const Vec4f plane_point_cs = planes_cs[i].getPointOnPlane();

		const Vec4f plane_normal_cs = planes_cs[i].getNormal();

		// Transform from camera space -> world space, then world space -> object space.
		const Vec4f plane_point_ws = cam_to_world * plane_point_cs;
		const Vec4f normal_ws = normalise(cam_to_world * plane_normal_cs);

		frustum_clip_planes[i] = Planef(plane_point_ws, normal_ws);
	}

	this->num_frustum_clip_planes = 6;

	// Calculate frustum verts
	Vec4f verts_cs[8];
	verts_cs[0] = lens_center                               + right_os * -clip_sensor_width + up_os * -clip_sensor_height; // bottom left
	verts_cs[1] = lens_center                               + right_os *  clip_sensor_width + up_os * -clip_sensor_height; // bottom right
	verts_cs[2] = lens_center                               + right_os *  clip_sensor_width + up_os *  clip_sensor_height; // top right
	verts_cs[3] = lens_center                               + right_os * -clip_sensor_width + up_os *  clip_sensor_height; // top left
	verts_cs[4] = lens_center + forwards_os * max_draw_dist + right_os * -clip_sensor_width + up_os * -clip_sensor_height; // bottom left
	verts_cs[5] = lens_center + forwards_os * max_draw_dist + right_os *  clip_sensor_width + up_os * -clip_sensor_height; // bottom right
	verts_cs[6] = lens_center + forwards_os * max_draw_dist + right_os *  clip_sensor_width + up_os *  clip_sensor_height; // top right
	verts_cs[7] = lens_center + forwards_os * max_draw_dist + right_os * -clip_sensor_width + up_os *  clip_sensor_height; // top left

	frustum_aabb = js::AABBox::emptyAABBox();
	for(int i=0; i<8; ++i)
	{
		assert(verts_cs[i][3] == 1.f);
		const Vec4f frustum_vert_ws = cam_to_world * verts_cs[i];
		//conPrint("frustum_verts " + toString(i) + ": " + frustum_verts[i].toString());
		frustum_aabb.enlargeToHoldPoint(frustum_vert_ws);
	}
}


void OpenGLScene::setIdentityCameraTransform()
{
	camera_type = CameraType_Identity;
	this->world_to_camera_space_matrix = Matrix4f::identity();
	this->cam_to_world = Matrix4f::identity();

	this->num_frustum_clip_planes = 0; // TEMP: just don't do clipping currently.
	this->frustum_aabb = js::AABBox(Vec4f(-1, -1, -1, 1), Vec4f(1, 1, 1, 1));
}


void OpenGLEngine::setOrthoCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float render_aspect_ratio_, float lens_shift_up_distance_,
	float lens_shift_right_distance_)
{
	current_scene->setOrthoCameraTransform(world_to_camera_space_matrix_, sensor_width_, render_aspect_ratio_, lens_shift_up_distance_, lens_shift_right_distance_, this->getViewPortAspectRatio());
}

void OpenGLEngine::setDiagonalOrthoCameraTransform(const Matrix4f& world_to_camera_space_matrix_, float sensor_width_, float render_aspect_ratio_)
{
	current_scene->setDiagonalOrthoCameraTransform(world_to_camera_space_matrix_, sensor_width_, render_aspect_ratio_, this->getViewPortAspectRatio());
}


void OpenGLEngine::setIdentityCameraTransform()
{
	current_scene->setIdentityCameraTransform();
}


void OpenGLEngine::setCurrentTime(float time)
{
	this->current_time = time;
}


// Average spectral radiances, weighted for RGB curves, from the sky model (without sun) for the sky model thetas.
// Generated with SkyModel2Generator::generateAvSpectralRadianceData().
static const float sky_av_spec_rad_data[] = {
	80390680.f, 94338770.f, 123985290.f,
	80350860.f, 94294856.f, 123960400.f,
	80267480.f, 94205390.f, 123823580.f,
	80104290.f, 94045090.f, 123622810.f,
	79887096.f, 93813600.f, 123400760.f,
	79616410.f, 93523640.f, 123037770.f,
	79258620.f, 93190240.f, 122592040.f,
	78833360.f, 92762000.f, 122113380.f,
	78354010.f, 92312370.f, 121596140.f,
	77829896.f, 91752820.f, 120949040.f,
	77246710.f, 91144590.f, 120235960.f,
	76578950.f, 90485210.f, 119479270.f,
	75857330.f, 89768070.f, 118648420.f,
	75077640.f, 88977384.f, 117687470.f,
	74245830.f, 88129960.f, 116680660.f,
	73363530.f, 87222650.f, 115627920.f,
	72426870.f, 86214810.f, 114485430.f,
	71445340.f, 85194260.f, 113205864.f,
	70361520.f, 84089250.f, 111879920.f,
	69241580.f, 82959656.f, 110501000.f,
	68086740.f, 81756320.f, 109074610.f,
	66894920.f, 80488070.f, 107520510.f,
	65632212.f, 79194050.f, 105884040.f,
	64315956.f, 77815230.f, 104123650.f,
	62934050.f, 76377390.f, 102340960.f,
	61535456.f, 74886840.f, 100538410.f,
	60089868.f, 73376260.f, 98601550.f,
	58590548.f, 71790060.f, 96594240.f,
	57049190.f, 70142230.f, 94508710.f,
	55487044.f, 68420440.f, 92284904.f,
	53873670.f, 66650984.f, 90028900.f,
	52198100.f, 64844760.f, 87613680.f,
	50513476.f, 62969190.f, 85109410.f,
	48839156.f, 61013020.f, 82662750.f,
	47071212.f, 59053516.f, 80012970.f,
	45283940.f, 57025424.f, 77295336.f,
	43452856.f, 54910596.f, 74373940.f,
	41583256.f, 52734564.f, 71245440.f,
	39692264.f, 50458010.f, 67917040.f,
	37726204.f, 48062380.f, 64467476.f,
	35671490.f, 45602970.f, 60808050.f,
	33583564.f, 42963250.f, 56828772.f,
	31324304.f, 40228810.f, 52637376.f,
	29017694.f, 37201428.f, 48032696.f,
	26489964.f, 33911652.f, 42943376.f,
	23825512.f, 30221838.f, 37419844.f,
	20817200.f, 26030846.f, 31207578.f,
	17286222.f, 21221540.f, 24417692.f,
	13440836.f, 15749220.f, 17195166.f,
	9031804.f, 9884696.f, 10332520.f,
	4487572.f, 4588253.f, 4924291.5f,
	1310750.5f, 1406245.9f, 1685797.4f,
	239037.28f, 272702.06f, 363127.75f,
	33752.348f, 39623.457f, 57423.773f,
	5899.076f, 5526.149f, 7572.385f,
	1061.1992f, 1251.5305f, 1259.0583f,
	124.07373f, 163.35097f, 37.012947f,
	4.4110293f, 7.385951f, -0.69128233f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
	0.f, 0.f, 0.f,
};
static_assert(staticArrayNumElems(sky_av_spec_rad_data) == 100 * 3, "staticArrayNumElems(sky_av_spec_rad_data) == 100 * 3");


// Sun spectral radiances, weighted for RGB curves, at the sky model thetas.
// Generated in SkyModel2Generator::makeSkyEnvMap().
static const float sun_spec_rad_data[] = {
25492523000000.f, 23473718000000.f, 21528905000000.f,
25484510000000.f, 23463434000000.f, 21513223000000.f,
25488857000000.f, 23467928000000.f, 21519642000000.f,
25482435000000.f, 23457843000000.f, 21502976000000.f,
25486932000000.f, 23460960000000.f, 21505201000000.f,
25474910000000.f, 23445945000000.f, 21483332000000.f,
25446587000000.f, 23409730000000.f, 21422810000000.f,
25431210000000.f, 23388410000000.f, 21389252000000.f,
25424497000000.f, 23374439000000.f, 21360275000000.f,
25392140000000.f, 23330290000000.f, 21289838000000.f,
25388827000000.f, 23318032000000.f, 21266644000000.f,
25357160000000.f, 23278417000000.f, 21200967000000.f,
25323524000000.f, 23234672000000.f, 21140316000000.f,
25280536000000.f, 23167687000000.f, 21038197000000.f,
25256480000000.f, 23139105000000.f, 20984816000000.f,
25217758000000.f, 23081188000000.f, 20892529000000.f,
25162515000000.f, 23006726000000.f, 20772838000000.f,
25112485000000.f, 22940842000000.f, 20664575000000.f,
25060755000000.f, 22871622000000.f, 20557643000000.f,
25002406000000.f, 22791116000000.f, 20433378000000.f,
24931025000000.f, 22695912000000.f, 20284527000000.f,
24876585000000.f, 22621301000000.f, 20153410000000.f,
24782260000000.f, 22494744000000.f, 19959032000000.f,
24694321000000.f, 22382234000000.f, 19786510000000.f,
24602540000000.f, 22250296000000.f, 19586070000000.f,
24512582000000.f, 22116854000000.f, 19381034000000.f,
24413481000000.f, 21982748000000.f, 19172665000000.f,
24299618000000.f, 21831292000000.f, 18946491000000.f,
24149353000000.f, 21641214000000.f, 18645537000000.f,
24029377000000.f, 21473413000000.f, 18391694000000.f,
23850178000000.f, 21235962000000.f, 18036703000000.f,
23668099000000.f, 20996325000000.f, 17675118000000.f,
23470748000000.f, 20737016000000.f, 17293417000000.f,
23286970000000.f, 20483899000000.f, 16923487000000.f,
23025980000000.f, 20133993000000.f, 16411908000000.f,
22751048000000.f, 19781250000000.f, 15897520000000.f,
22445254000000.f, 19384412000000.f, 15341277000000.f,
22104976000000.f, 18952097000000.f, 14734328000000.f,
21693184000000.f, 18421777000000.f, 14025746000000.f,
21231707000000.f, 17827850000000.f, 13240120000000.f,
20697156000000.f, 17151068000000.f, 12357455000000.f,
20014470000000.f, 16306796000000.f, 11298580000000.f,
19299125000000.f, 15396689000000.f, 10202650000000.f,
18352590000000.f, 14267156000000.f, 8910706000000.f,
17201104000000.f, 12932040000000.f, 7463626000000.f,
15779721000000.f, 11295045000000.f, 5838189600000.f,
13982450000000.f, 9347944000000.f, 4110298000000.f,
11685808000000.f, 7024187300000.f, 2373650200000.f,
8597981000000.f, 4311201000000.f, 873850140000.f,
4729751500000.f, 1680080600000.f, 55019454000.f,
793660100000.f, 137287600000.f, -22923274000.f,
315350.47f, 397667.25f, 515803.75f,
47948.36f, 65660.93f, 94096.984f,
4548.414f, 8537.616f, 10819.586f,
810.40015f, 746.2641f, 2220.2847f,
-194.83438f, 358.22525f, 527.6283f,
172.58765f, 58.606438f, -10.461005f,
-0.06289596f, 3.2585173f, 0.47782722f,
-0.067020684f, 0.57397836f, -0.07009879f,
-0.00016825758f, 0.0014409595f, -0.00017598132f,
-6.4087885e-10f, 5.4884928e-9f, -6.7029793e-10f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f,
0.f, 0.f, 0.f
};
static_assert(staticArrayNumElems(sun_spec_rad_data) == 100 * 3, "staticArrayNumElems(sun_spec_rad_data) == 100 * 3");


// Load two EXR maps from path_0 and path_1 and blend them together, using weights w0 and w1.
// Return blended map.
static Map2DRef loadAndBlendMaps(const std::string& path_0, const std::string& path_1, float w0, float w1)
{
#ifdef NO_EXR_SUPPORT
	throw glare::Exception("loadAndBlendMaps(): EXR support disabled.");
#else
	Map2DRef map_0 = EXRDecoder::decode(path_0);
	Map2DRef map_1 = EXRDecoder::decode(path_1);

	runtimeCheck(map_0.isType<ImageMapFloat>());
	runtimeCheck(map_1.isType<ImageMapFloat>());

	// Blend, store final result in map0
	ImageMapFloat* map_float_0 = map_0.downcastToPtr<ImageMapFloat>();
	ImageMapFloat* map_float_1 = map_1.downcastToPtr<ImageMapFloat>();
	runtimeCheck(map_float_0->getDataSize() == map_float_1->getDataSize());

	const size_t data_size = map_float_0->getDataSize();
	      float* const map0_data = map_float_0->getData();
	const float* const map1_data = map_float_1->getData();
	for(size_t z=0; z<data_size; ++z)
	{
		map0_data[z] = map0_data[z] * w0 + map1_data[z] * w1;
	}

	return map_0;
#endif
}


static int computeUniformFlagsForMat(const OpenGLMaterial& opengl_mat, const OpenGLMeshRenderData& mesh_data);


// Load maps for sun direction
void OpenGLEngine::loadMapsForSunDir()
{
	Timer timer;

	const float sun_theta = GeometrySampling::sphericalCoordsForDir(current_scene->sun_dir).y;

	// const float sun_theta = NICKMATHS_PIf * (float)z / (float)SkyModel2::numThetaSteps();
	// z = sun_theta / pi * numThetaSteps
	// z = sun_theta / pi * 100
	const float z_f = sun_theta / NICKMATHS_PIf * 100;
	const int MAX_INDEX = 60; // Only include up to index 60, since images past there are just all black and so are not included.
	const int z_0 = myClamp((int)z_f, 0, MAX_INDEX);
	const int z_1 = myClamp(z_0 + 1, 0, MAX_INDEX);
	const float frac = z_f - z_0;
	const float w0 = 1 - frac;
	const float w1 = frac;


	const Vec3f sun_spec_rad_0(sun_spec_rad_data[z_0 * 3 + 0], sun_spec_rad_data[z_0 * 3 + 1], sun_spec_rad_data[z_0 * 3 + 2]);
	const Vec3f sun_spec_rad_1(sun_spec_rad_data[z_1 * 3 + 0], sun_spec_rad_data[z_1 * 3 + 1], sun_spec_rad_data[z_1 * 3 + 2]);
	const Vec3f sun_spec_rad = sun_spec_rad_0 * w0 + sun_spec_rad_1 * w1;

	const float sun_solid_angle = 0.00006780608f; // See SkyModel2Generator::makeSkyEnvMap()
	current_scene->sun_spec_rad_times_solid_angle = sun_spec_rad.toVec4fVector() * sun_solid_angle;

	const Vec3f sky_av_spec_rad_0(sky_av_spec_rad_data[z_0 * 3 + 0], sky_av_spec_rad_data[z_0 * 3 + 1], sky_av_spec_rad_data[z_0 * 3 + 2]);
	const Vec3f sky_av_spec_rad_1(sky_av_spec_rad_data[z_1 * 3 + 0], sky_av_spec_rad_data[z_1 * 3 + 1], sky_av_spec_rad_data[z_1 * 3 + 2]);
	const Vec3f sky_av_spec_rad_ = sky_av_spec_rad_0 * w0 + sky_av_spec_rad_1 * w1;

	current_scene->sky_av_spec_rad = sky_av_spec_rad_.toVec4fVector();
	current_scene->sun_and_sky_av_spec_rad = current_scene->sky_av_spec_rad + current_scene->sun_spec_rad_times_solid_angle / Maths::get4Pi<float>();


	const std::string sky_gl_data_dir = data_dir + "/gl_data/sky";

	// Load diffuse irradiance cube maps (face maps are in diffuse_sky_no_sun_x_y.exr)
	// These textures are generated by the code in glare-core\trunk\opengl\EnvMapProcessing.cpp
	{
		std::vector<Map2DRef> face_maps(6);
		for(int i=0; i<6; ++i) // For each cube face:
		{
			face_maps[i] = loadAndBlendMaps(
				sky_gl_data_dir + "/diffuse_sky_no_sun_" + toString(z_0) + "_" + toString(i) + ".exr",
				sky_gl_data_dir + "/diffuse_sky_no_sun_" + toString(z_1) + "_" + toString(i) + ".exr",
				w0, w1
			);
		}

		TextureParams tex_params;
		tex_params.filtering = float_texture_filtering_support ? OpenGLTexture::Filtering_Bilinear : OpenGLTexture::Filtering_Nearest;
		tex_params.use_mipmaps = false;
		tex_params.allow_compression = false;
		this->cosine_env_tex = loadCubeMap(face_maps, tex_params);
	}

	// Load specular reflection map (specular_refl_sky_no_sun_combined_x.exr)
	// These textures are generated by the code in glare-core\trunk\opengl\EnvMapProcessing.cpp
	{
		Map2DRef specular_refl_map = loadAndBlendMaps(
			sky_gl_data_dir + "/specular_refl_sky_no_sun_combined_" + toString(z_0) + ".exr",
			sky_gl_data_dir + "/specular_refl_sky_no_sun_combined_" + toString(z_1) + ".exr",
			w0, w1
		);

		TextureParams tex_params;
		tex_params.filtering = float_texture_filtering_support ? OpenGLTexture::Filtering_Bilinear : OpenGLTexture::Filtering_Nearest;
		tex_params.use_mipmaps = false;
		tex_params.allow_compression = false;
		tex_params.wrapping = OpenGLTexture::Wrapping_MirroredRepeat; // We will use mirroring to reflect the one side of the sphere we have in the texture map.
		this->specular_env_tex = getOrLoadOpenGLTextureForMap2D(OpenGLTextureKey("specular reflection map" + toString(sun_theta)), *specular_refl_map, tex_params);
	}


	// Load hi-res env map (sky_no_sun_x.exr)
	// These textures are generated in N:\indigo\trunk\indigo\SkyModel2Generator.cpp, SkyModel2Generator::makeSkyEnvMap().
	{
		Map2DRef env_map = loadAndBlendMaps(
			sky_gl_data_dir + "/sky_no_sun_" + toString(z_0) + ".exr",
			sky_gl_data_dir + "/sky_no_sun_" + toString(z_1) + ".exr",
			w0, w1
		);

		TextureParams tex_params;
		tex_params.filtering = float_texture_filtering_support ? OpenGLTexture::Filtering_Bilinear : OpenGLTexture::Filtering_Nearest;
		tex_params.wrapping = OpenGLTexture::Wrapping_Repeat;
		tex_params.allow_compression = false;
		tex_params.use_mipmaps = false;
		tex_params.wrapping = OpenGLTexture::Wrapping_MirroredRepeat; // We will use mirroring to reflect the one side of the sphere we have in the texture map.
		this->current_scene->env_ob->materials[0].albedo_texture = getOrLoadOpenGLTextureForMap2D(OpenGLTextureKey("hi res env map" + toString(sun_theta)), *env_map, tex_params);
		// TODO: Pass the T wrapping mode in at texture creation (e.g. a Wrapping_MirroredRepeatSClampT value in OpenGLTexture::Wrapping) instead of calling setTWrappingEnabled()
		// afterwards.  With bindless textures, sampler state can't be changed once a texture has a bindless handle, and getOrLoadOpenGLTextureForMap2D() can return a cached
		// texture that already has one, so this call gives GL_INVALID_OPERATION.  cloud_env_texture does the same thing (Wrapping_Repeat + setTWrappingEnabled(false)).
		this->current_scene->env_ob->materials[0].albedo_texture->setTWrappingEnabled(false); // Disable wrapping in vertical direction to avoid grey dot straight up.

		this->current_scene->env_ob->materials[0].tex_matrix = Matrix2f(-1 / Maths::get2Pi<float>(), 0, 0, 1 / Maths::pi<float>());
		this->current_scene->env_ob->materials[0].uniform_flags = computeUniformFlagsForMat(this->current_scene->env_ob->materials[0], *this->current_scene->env_ob->mesh_data);
	}

	current_scene->loaded_maps_for_sun_dir = true;

	global_sky_probe_needs_bake = true; // cosine_env_tex has changed, so the global sky probe is stale.

	conPrint("OpenGLEngine::loadMapsForSunDir took " + timer.elapsedStringNSigFigs(5));
}


void OpenGLEngine::setSunDir(const Vec4f& d)
{
	if(d != current_scene->sun_dir)
	{
		current_scene->sun_dir = d;

		if(myMax(std::fabs(d[0]), std::fabs(d[1])) < 1.0e-5f)
			current_scene->sun_phi = 0;
		else
			current_scene->sun_phi = std::atan2(d[1], d[0]);

		current_scene->loaded_maps_for_sun_dir = false; // reload maps

		setEnvMapTransform(Matrix3f::rotationAroundZAxis(current_scene->sun_phi));
	}
}


const Vec4f OpenGLEngine::getSunDir() const
{
	return current_scene->sun_dir;
}


void OpenGLEngine::setEnvMapTransform(const Matrix3f& transform)
{
	this->current_scene->env_ob->ob_to_world_matrix = Matrix4f(transform, Vec3f(0.f));
	this->current_scene->env_ob->ob_to_world_matrix.getUpperLeftInverseTranspose(/*inverse trans out=*/this->current_scene->env_ob->ob_to_world_normal_matrix);

	if(this->current_scene->env_ob->per_ob_vert_data_index >= 0) // If the env object has a per-object data spot (allocated in setEnvMat()):
		updateObjectDataOnGPU(*this->current_scene->env_ob);
}


void OpenGLEngine::setEnvMat(const OpenGLMaterial& env_mat_)
{
	this->current_scene->env_ob->materials[0] = env_mat_;
	if(this->current_scene->env_ob->materials[0].shader_prog.isNull())
		this->current_scene->env_ob->materials[0].shader_prog = env_prog;

	// The env object isn't added with addObject(), so allocate its per-object data spot here, if not done already.  Freed in removeScene().
	if(ob_data_gpu_resident && (this->current_scene->env_ob->per_ob_vert_data_index < 0))
	{
		this->current_scene->env_ob->per_ob_vert_data_index = allocPerObVertDataBufferSpot();
		updateObjectDataOnGPU(*this->current_scene->env_ob);
	}

	this->current_scene->env_ob->materials[0].uniform_flags = computeUniformFlagsForMat(this->current_scene->env_ob->materials[0], *this->current_scene->env_ob->mesh_data);

	rebuildDenormalisedDrawData(*this->current_scene->env_ob);
}


void OpenGLEngine::setCirrusTexture(const Reference<OpenGLTexture>& tex)
{
	this->cirrus_tex = tex;
}


void OpenGLEngine::setDetailTexture(int index, const Reference<OpenGLTexture>& tex)
{
	assert(index >= 0 && index < 4);
	if(index >= 0 && index < 4)
		this->detail_tex[index] = tex;
	else
		throw glare::Exception("invalid detail texture index: " + toString(index));
}


void OpenGLEngine::setDetailHeightmap(int index, const OpenGLTextureRef& tex)
{
	assert(index >= 0 && index < 4);
	if(index >= 0 && index < 4)
		this->detail_heightmap[index] = tex;
	else
		throw glare::Exception("invalid detail heightmap index: " + toString(index));
}


void OpenGLEngine::setDetailNormalMap(int index, const OpenGLTextureRef& tex)
{
	assert(index >= 0 && index < 4);
	if(index >= 0 && index < 4)
		this->detail_normal_map[index] = tex;
	else
		throw glare::Exception("invalid detail normal map index: " + toString(index));
}


OpenGLTextureRef OpenGLEngine::getDetailTexture(int index) const
{
	if(index >= 0 && index < 4)
		return detail_tex[index];
	else
		return NULL;
}


OpenGLTextureRef OpenGLEngine::getDetailHeightmap(int index) const
{
	if(index >= 0 && index < 4)
		return detail_heightmap[index];
	else
		return NULL;
}


void OpenGLEngine::getUniformLocations(Reference<OpenGLProgram>& prog)
{
	prog->uniform_locations.diffuse_tex_location			= prog->getUniformLocation("diffuse_tex");
	prog->uniform_locations.metallic_roughness_tex_location	= prog->getUniformLocation("metallic_roughness_tex");
	prog->uniform_locations.emission_tex_location			= prog->getUniformLocation("emission_tex");
	prog->uniform_locations.backface_albedo_tex_location	= prog->getUniformLocation("backface_albedo_tex");
	prog->uniform_locations.transmission_tex_location		= prog->getUniformLocation("transmission_tex");
	prog->uniform_locations.normal_map_location				= prog->getUniformLocation("normal_map");
	prog->uniform_locations.combined_array_tex_location		= prog->getUniformLocation("combined_array_tex");
	prog->uniform_locations.cosine_env_tex_location			= prog->getUniformLocation("cosine_env_tex");
	prog->uniform_locations.probe_irradiance_tex_location	= prog->getUniformLocation("probe_irradiance_tex");
	prog->uniform_locations.env_proj_matrix_location		= prog->getUniformLocation("env_proj_matrix");

	prog->uniform_locations.specular_env_tex_location		= prog->getUniformLocation("specular_env_tex");
	prog->uniform_locations.lightmap_tex_location			= prog->getUniformLocation("lightmap_tex");
	prog->uniform_locations.fbm_tex_location				= prog->getUniformLocation("fbm_tex");
	prog->uniform_locations.cirrus_tex_location				= prog->getUniformLocation("cirrus_tex");
	prog->uniform_locations.cloud_env_tex_location			= prog->getUniformLocation("cloud_env_tex");
	prog->uniform_locations.cloud_shape_tex_location		= prog->getUniformLocation("cloud_shape_tex");
	prog->uniform_locations.cloud_detail_tex_location		= prog->getUniformLocation("cloud_detail_tex");
	prog->uniform_locations.main_colour_texture_location	= prog->getUniformLocation("main_colour_texture");
	prog->uniform_locations.main_normal_texture_location	= prog->getUniformLocation("main_normal_texture");
	prog->uniform_locations.main_depth_texture_location		= prog->getUniformLocation("main_depth_texture");
	prog->uniform_locations.caustic_tex_location				= prog->getUniformLocation("caustic_tex");
	prog->uniform_locations.detail_tex_0_location			= prog->getUniformLocation("detail_tex_0");
	prog->uniform_locations.detail_tex_1_location			= prog->getUniformLocation("detail_tex_1");
	prog->uniform_locations.detail_tex_2_location			= prog->getUniformLocation("detail_tex_2");
	prog->uniform_locations.detail_tex_3_location			= prog->getUniformLocation("detail_tex_3");
	prog->uniform_locations.detail_heightmap_0_location		= prog->getUniformLocation("detail_heightmap_0");
	prog->uniform_locations.detail_normal_map_3_location	= prog->getUniformLocation("detail_normal_map_3");
	prog->uniform_locations.blue_noise_tex_location			= prog->getUniformLocation("blue_noise_tex");
	prog->uniform_locations.aurora_tex_location				= prog->getUniformLocation("aurora_tex");
	prog->uniform_locations.ssao_tex_location				= prog->getUniformLocation("ssao_tex");
	prog->uniform_locations.ssao_specular_tex_location		= prog->getUniformLocation("ssao_specular_tex");
	prog->uniform_locations.prepass_depth_tex_location		= prog->getUniformLocation("prepass_depth_tex");
	prog->uniform_locations.prepass_normal_tex_location		= prog->getUniformLocation("prepass_normal_tex");
	//prog->uniform_locations.snow_ice_normal_map_location	= prog->getUniformLocation("snow_ice_normal_map");

	prog->uniform_locations.dynamic_depth_tex_location		= prog->getUniformLocation("dynamic_depth_tex");
	prog->uniform_locations.static_depth_tex_location		= prog->getUniformLocation("static_depth_tex");

	//prog->uniform_locations.proj_view_model_matrix_location	= prog->getUniformLocation("proj_view_model_matrix");

	prog->uniform_locations.num_blob_positions_location		= prog->getUniformLocation("num_blob_positions");
	prog->uniform_locations.blob_positions_location			= prog->getUniformLocation("blob_positions");
}


struct BuildFBMNoiseTask : public glare::Task
{
	virtual void run(size_t /*thread_index*/)
	{
		float* const data_ = imagemap->getData();
		for(int y=begin_y; y<end_y; ++y)
		for(int x=0; x<(int)W; ++x)
		{
			float px = (float)x * (4.f / W);
			float py = (float)y * (4.f / W);

			// 1024 pixels are covered by 4 perlin noise grid cells for base octave.  So each cell corresponds to 1024 / 4 = 256 pixels.
			// So we need 8 octaves to get pixel-detail noise.
			const float v =  PerlinNoise::periodicFBM(px, py, /*num octaves=*/8, /*period=*/4);
			const float normalised_v = 0.5f + 0.5f*v; // Map from [-1, 1] to [0, 1].

			//const float v = Voronoi::voronoiFBM(Vec2f(px, py), /*num octaves=*/8);
			//const float normalised_v = 0.5f*v; // Map from [-1, 1] to [0, 1].

			data_[y * W + x] = normalised_v;
		}
	}

	ImageMapFloatRef imagemap;
	size_t W;
	int begin_y, end_y;
};


// Horizontal direction normal to the sun direction, spanning the plane that the underwater caustics are projected onto.
static Vec4f causticRightWS(const Vec4f& sun_dir)
{
	const Vec4f right = crossProduct(sun_dir, Vec4f(0, 0, 1, 0));
	const float right_len = right.length();
	return (right_len > 1.0e-6f) ? (right * (1 / right_len)) : Vec4f(1, 0, 0, 0); // Any horizontal direction will do when the sun is straight up.
}


// Water optical properties, per metre, at ~650/550/450 nm.  Approximate values, after Petzold's measurements as tabulated
// in Mobley, 'Light and Water'.  Absorption is pure water (Pope & Fry) plus, for coastal water, chlorophyll and dissolved
// organic matter, which absorb most in the blue.  Scattering is from suspended particles, rising gently towards the blue.
// The coefficients are linear in the concentration of what is in the water, so are interpolated linearly by turbidity.
static void setWaterUniforms(MaterialCommonUniforms& uniforms, float water_turbidity)
{
	const Vec4f clear_ocean_sigma_a(0.35f, 0.065f, 0.02f, 0);
	const Vec4f clear_ocean_sigma_s(0.03f, 0.035f, 0.04f, 0);
	const Vec4f coastal_sigma_a    (0.40f, 0.15f,  0.1f,  0); // (0.40, 0.15, 0.22)
	const Vec4f coastal_sigma_s    (0.19f, 0.22f,  0.25f, 0);

	const float t = myClamp(water_turbidity, 0.f, 1.f);
	uniforms.water_sigma_a = clear_ocean_sigma_a + (coastal_sigma_a - clear_ocean_sigma_a) * t;
	uniforms.water_sigma_s = clear_ocean_sigma_s + (coastal_sigma_s - clear_ocean_sigma_s) * t;
	uniforms.water_sigma_t = uniforms.water_sigma_a + uniforms.water_sigma_s;

	// Distance through the water past which the scene behind is attenuated to nothing: transmittance < exp(-8) ~= 3.4e-4.
	// T = exp(-sigma_t d)  =>  d = -log(T) / sigma_t ~= 8 / sigma_t.  Uses the smallest component, the least attenuated wavelength.
	const float min_sigma_t = myMin(uniforms.water_sigma_t[0], uniforms.water_sigma_t[1], uniforms.water_sigma_t[2]);
	uniforms.water_sigma_t[3] = 8.f / min_sigma_t;
}


// Horizontal direction normal to the sun direction, used as the 'right' axis of the shadow map basis.
static Vec4f shadowMapRightWS(const Vec4f& sun_dir)
{
	const Vec4f right = crossProduct(Vec4f(0, 0, 1, 0), sun_dir);
	const float right_len = right.length();
	return (right_len > 1.0e-6f) ? (right * (1 / right_len)) : Vec4f(1, 0, 0, 0); // Any horizontal direction will do when the sun is straight up.
}


// See https://www.khronos.org/opengl/wiki/Program_Introspection#Uniforms_and_blocks
static size_t getSizeOfUniformBlockInOpenGL(OpenGLProgramRef& prog, const char* block_name)
{
	const GLuint block_index = glGetUniformBlockIndex(prog->program, block_name);
	if(block_index == GL_INVALID_INDEX)
		throw glare::Exception("getSizeOfUniformBlockInOpenGL(): No such named uniform block '" + std::string(block_name) + "'");
	GLint size = 0;
	glGetActiveUniformBlockiv(prog->program, block_index, GL_UNIFORM_BLOCK_DATA_SIZE, &size);
	return size;
}


static void printFieldOffsets(OpenGLProgramRef& prog, const char* block_name)
{
#if !defined(EMSCRIPTEN)
	const GLuint block_index = glGetUniformBlockIndex(prog->program, block_name);
	if(block_index == GL_INVALID_INDEX)
		throw glare::Exception("printFieldOffsets(): No such named uniform block '" + std::string(block_name));

	GLint num_fields = 0;
	glGetActiveUniformBlockiv(prog->program, block_index, GL_UNIFORM_BLOCK_ACTIVE_UNIFORMS, &num_fields); // Get 'number of active uniforms within this block'.

	std::map<int, std::string> offset_to_name;
	for(int i=0; i<num_fields; ++i)
	{
		char buf[2048];
		GLsizei string_len = 0;
		glGetActiveUniformName(prog->program, i, sizeof(buf), &string_len, buf);
		std::string name(buf, buf + string_len);
		//conPrint(name);

		// Get offset:
		GLuint index = i;
		GLint offset = 0;
		glGetActiveUniformsiv(prog->program, /*uniformCount=*/1, /*indices=*/&index, GL_UNIFORM_OFFSET, &offset);
		//printVar(offset);

		offset_to_name[offset] = name;
	}
	for(auto it = offset_to_name.begin(); it != offset_to_name.end(); ++it)
	{
		conPrint("Offset " + toString(it->first) + ": " + it->second);
	}
	conPrint("Struct size: " + toString(getSizeOfUniformBlockInOpenGL(prog, block_name)));
#endif
}


void checkUniformBlockSize(OpenGLProgramRef prog, const char* block_name, size_t target_size)
{
	const size_t block_size = getSizeOfUniformBlockInOpenGL(prog, block_name);
	if(block_size != target_size)
	{
		conPrint("Uniform block '" + std::string(block_name) + "' had size " + toString(block_size) + " B, expected " + toString(target_size) + " B.");
		printFieldOffsets(prog, block_name);
		assert(0);
	}
}


static void bindUniformBlockToProgram(OpenGLProgramRef prog, const char* name, int binding_point_index)
{
	unsigned int block_index = glGetUniformBlockIndex(prog->program, name);
	assert(block_index != GL_INVALID_INDEX);
	glUniformBlockBinding(prog->program, block_index, /*binding point=*/binding_point_index);
}


// See https://registry.khronos.org/OpenGL-Refpages/gl4/html/glShaderStorageBlockBinding.xhtml
void bindShaderStorageBlockToProgram(OpenGLProgramRef prog, const char* name, int binding_point_index)
{
#if defined(OSX) || defined(EMSCRIPTEN)
	assert(0); // glShaderStorageBlockBinding is not defined on Mac. (SSBOs are not supported)
#else
	unsigned int storage_block_index = glGetProgramResourceIndex(prog->program, GL_SHADER_STORAGE_BLOCK, name);
	assert(storage_block_index != GL_INVALID_INDEX);
	glShaderStorageBlockBinding(prog->program, storage_block_index, /*binding point=*/binding_point_index);
#endif
}


static const int FINAL_IMAGING_BLOOM_STRENGTH_UNIFORM_INDEX = 0;
static const int FINAL_IMAGING_EXPOSURE_FACTOR_UNIFORM_INDEX = 1;
static const int FINAL_IMAGING_SATURATION_MULTIPLIER_UNIFORM_INDEX = 2;
static const int FINAL_IMAGING_BLUR_TEX_UNIFORM_START = 3;

static const int OIT_COMPOSITE_TRANSPARENT_ACCUM_TEX_UNIFORM_INDEX = 0;
static const int OIT_COMPOSITE_TOTAL_TRANSMITTANCE_TEX_UNIFORM_INDEX = 1;

static const int NUM_BLUR_DOWNSIZES = 6;

static const int PHONG_UBO_BINDING_POINT_INDEX = 0;
static const int SHARED_VERT_UBO_BINDING_POINT_INDEX = 1;
static const int PER_OBJECT_VERT_UBO_BINDING_POINT_INDEX = 2;
static const int DEPTH_UNIFORM_UBO_BINDING_POINT_INDEX = 3;
static const int MATERIAL_COMMON_UBO_BINDING_POINT_INDEX = 4;
static const int LIGHT_DATA_UBO_BINDING_POINT_INDEX = 5; // Just used on Mac
static const int JOINT_MATRICES_UBO_BINDING_POINT_INDEX = 6;
static const int OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX = 7;
static const int FOG_SETTINGS_UBO_BINDING_POINT_INDEX = 8;
static const int CLOUD_SETTINGS_UBO_BINDING_POINT_INDEX = 9;

static const int LIGHT_DATA_SSBO_BINDING_POINT_INDEX = 0;
static const int PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX = 1;
static const int PHONG_DATA_SSBO_BINDING_POINT_INDEX = 2;
static const int OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX = 3;
static const int JOINT_MATRICES_SSBO_BINDING_POINT_INDEX = 4;
static const int DATA_UPDATES_SSBO_BINDING_POINT_INDEX = 5;


static const size_t MAX_BUFFERED_DRAW_COMMANDS = 16384;


struct DataUpdateStruct
{
	PerObjectVertUniforms data;

	uint32 write_index; // location to write data to

	uint32 padding_0;
	uint32 padding_1;
	uint32 padding_2;
};


bool OpenGLEngine::static_init_done = false;


void OpenGLEngine::staticInit()
{
	if(static_init_done)
		return;

#if !defined(OSX) && !defined(EMSCRIPTEN)
	if(gl3wInit() != 0)
	{
		conPrint("gl3wInit failed.");
		return;
	}
#endif

	OpenGLExtensions::init();

	static_init_done = true;
}


void OpenGLEngine::initialise(const std::string& data_dir_, Reference<TextureServer> texture_server_, PrintOutput* print_output_, glare::TaskManager* main_task_manager_, glare::TaskManager* high_priority_task_manager_,
	Reference<glare::Allocator> mem_allocator_)
{
	ZoneScoped; // Tracy profiler

	data_dir = data_dir_;
	shaders_dir = data_dir_ + "/shaders";
	texture_server = texture_server_;
	print_output = print_output_;
	main_task_manager = main_task_manager_;
	high_priority_task_manager = high_priority_task_manager_;
	mem_allocator = mem_allocator_;

	if(!static_init_done)
		staticInit();

	this->opengl_vendor		= std::string((const char*)glGetString(GL_VENDOR));
	this->opengl_renderer	= std::string((const char*)glGetString(GL_RENDERER));
	this->opengl_version	= std::string((const char*)glGetString(GL_VERSION));
	this->glsl_version		= std::string((const char*)glGetString(GL_SHADING_LANGUAGE_VERSION));

#if !defined(OSX) && !defined(EMSCRIPTEN)
	// Check to see if OpenGL 3.0 is supported, which is required for our VAO usage etc...  (See https://www.opengl.org/wiki/History_of_OpenGL#OpenGL_3.0_.282008.29 etc..)
	if(!gl3wIsSupported(3, 0))
	{
		init_succeeded = false;
		initialisation_error_msg = "OpenGL version is too old (< v3.0), version is " + std::string((const char*)glGetString(GL_VERSION));
		conPrint(initialisation_error_msg);
		return;
	}
#endif

	if(settings.enable_debug_output)
	{
#if !defined(OSX) && !defined(EMSCRIPTEN) // Apple doesn't seem to support glDebugMessageCallback: (https://stackoverflow.com/questions/24836127/gldebugmessagecallback-on-osx-xcode-5)
		// Enable error message handling,.
		// See "Porting Source to Linux: Valve's Lessons Learned": https://developer.nvidia.com/sites/default/files/akamai/gamedev/docs/Porting%20Source%20to%20Linux.pdf
		glDebugMessageCallback(myMessageCallback, this); 
		glEnable(GL_DEBUG_OUTPUT);

		// Disable glPushDebugGroup/glPopDebugGroup notifications.
		glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_PUSH_GROUP, GL_DONT_CARE, 0, NULL, GL_FALSE);
		glDebugMessageControl(GL_DONT_CARE, GL_DEBUG_TYPE_POP_GROUP,  GL_DONT_CARE, 0, NULL, GL_FALSE);

		// glEnable(GL_DEBUG_OUTPUT_SYNCHRONOUS); // When this is enabled the offending gl call will be on the call stack when the message callback is called.
#endif
	}

	// Check if anisotropic texture filtering is available, and get max anisotropy if so.  
	// See 'Texture Mapping in OpenGL: Beyond the Basics' - http://www.informit.com/articles/article.aspx?p=770639&seqNum=2
	//if(GLEW_EXT_texture_filter_anisotropic)
	// According to https://paroj.github.io/gltut/Texturing/Tut15%20Anisotropy.html#d5e11942, while anisotropic filtering is not technically part of core OpenGL (is still an extension)
	// It's always supported in practice.
	{
		glGetFloatv(GL_MAX_TEXTURE_MAX_ANISOTROPY_EXT, &max_anisotropy);
	}

	this->texture_compression_s3tc_support = false;
	this->texture_compression_ETC_support = false;
#if defined(OSX) || EMSCRIPTEN
	this->texture_compression_BC6H_support = false; // Initial value, can be enabled by EXT_texture_compression_bptc detection below.
#else
	this->texture_compression_BC6H_support = true;
#endif
	this->GL_ARB_bindless_texture_support = false;
	this->clip_control_support = false;
	this->GL_ARB_shader_storage_buffer_object_support = false;
	this->GL_ARB_pipeline_statistics_query_support = false;
	this->parallel_shader_compile_support = false;
	this->EXT_color_buffer_float_support = false;
#if EMSCRIPTEN
	this->float_texture_filtering_support = false; // Filtering of floating point textures is not available by default in WebGL, but can be enabled by OES_texture_float_linear extension.
#else
	this->float_texture_filtering_support = true;
#endif
	this->EXT_disjoint_timer_query_webgl2_support = false;
	this->GL_EXT_memory_object_support = false;
	this->GL_EXT_memory_object_win32_support = false;
	this->GL_EXT_win32_keyed_mutex_support = false;

	// Check OpenGL extensions
	GLint n = 0;
	glGetIntegerv(GL_NUM_EXTENSIONS, &n);
	for(GLint i = 0; i < n; i++)
	{
		const char* ext = (const char*)glGetStringi(GL_EXTENSIONS, i);
		// conPrint("Extension " + toString(i) + ": " + std::string(ext));
		if(stringEqual(ext, "GL_EXT_texture_compression_s3tc")) this->texture_compression_s3tc_support = true;
		if(stringEqual(ext, "GL_ARB_bindless_texture")) this->GL_ARB_bindless_texture_support = true;
		if(stringEqual(ext, "GL_ARB_clip_control")) this->clip_control_support = true;
		if(stringEqual(ext, "GL_ARB_shader_storage_buffer_object")) this->GL_ARB_shader_storage_buffer_object_support = true;
		if(stringEqual(ext, "GL_ARB_pipeline_statistics_query")) this->GL_ARB_pipeline_statistics_query_support = true;
		if(stringEqual(ext, "GL_KHR_parallel_shader_compile")) parallel_shader_compile_support = true;
		if(stringEqual(ext, "GL_EXT_memory_object")) GL_EXT_memory_object_support = true;
		if(stringEqual(ext, "GL_EXT_memory_object_win32")) GL_EXT_memory_object_win32_support = true;
		if(stringEqual(ext, "GL_EXT_win32_keyed_mutex")) GL_EXT_win32_keyed_mutex_support = true;

#if EMSCRIPTEN
		if(stringEqual(ext, "WEBGL_compressed_texture_s3tc")) this->texture_compression_s3tc_support = true;
		if(stringEqual(ext, "WEBGL_compressed_texture_etc")) this->texture_compression_ETC_support = true; // See https://registry.khronos.org/webgl/specs/latest/2.0/#5.37, ("No ETC2 and EAC compressed texture formats")
		if(stringEqual(ext, "EXT_color_buffer_float")) this->EXT_color_buffer_float_support = true;
		if(stringEqual(ext, "EXT_clip_control")) this->clip_control_support = true;
		if(stringEqual(ext, "OES_texture_float_linear")) this->float_texture_filtering_support = true;
		if(stringEqual(ext, "EXT_texture_compression_bptc")) this->texture_compression_BC6H_support = true;
		if(stringEqual(ext, "EXT_disjoint_timer_query_webgl2")) this->EXT_disjoint_timer_query_webgl2_support = true;
#endif
	}

	// Get max texture size
	glGetIntegerv(GL_MAX_TEXTURE_SIZE, &this->max_texture_size);

#if defined(OSX)
	// Am pretty sure there is no bindless texture support on Mac (bindless texture support is opengl 4.0), set it to false anyway to make sure OpenGLTexture::getBindlessTextureHandle() is not called.
	this->GL_ARB_bindless_texture_support = false;
#endif

#if EMSCRIPTEN
	// WebGL doesn't support glBlendFunci which we need for order-independent transparency, so don't use on Web.
	this->use_order_indep_transparency = false;
#else
	this->use_order_indep_transparency = settings.render_to_offscreen_renderbuffers;
#endif

	// Query amount of GPU RAM available.  See https://stackoverflow.com/questions/4552372/determining-available-video-memory
	this->total_available_GPU_mem_B = 0;
	this->total_available_GPU_VBO_mem_B = 0;

	// For nvidia drivers:
	if(StringUtils::containsString(::toLowerCase(opengl_vendor), "nvidia"))
	{
		GLint available_kB = 0;
		glGetIntegerv(GPU_MEMORY_INFO_TOTAL_AVAILABLE_MEMORY_NVX, &available_kB);
		GLenum code = glGetError();
		if(code == GL_NO_ERROR)
		{
			this->total_available_GPU_mem_B = (uint64)available_kB * 1024;
		}
	}

	// For AMD drivers:
	if(StringUtils::containsString(::toLowerCase(opengl_vendor), "amd"))
	{
		GLint available_kB[4] = { 0, 0, 0, 0 };
		glGetIntegerv(VBO_FREE_MEMORY_ATI, available_kB); // "The query returns a 4-tuple integer where the values are in Kbyte ..."
		GLenum code = glGetError();
		if(code == GL_NO_ERROR)
		{
			this->total_available_GPU_VBO_mem_B = (uint64)available_kB[0] * 1024; // "param[0] - total memory free in the pool": https://www.khronos.org/registry/OpenGL/extensions/ATI/ATI_meminfo.txt
		}
	}

	// Work out a good size to use for VBOs.
	// If the VBO size is much too small (like 8MB), some allocations won't fit in an empty VBO.
	// If the VBO size is a little too small, then multiple VBOs will be allocated and we will have to pay the driver overhead of changing VBO bindings.
	// if the VBO size is much to big, and it can't actually fit in GPU RAM, it will be allocated in host RAM (tested on RTX 3080), which results in catastrophically bad performance.
	// Note that the VBO size will be used individually for both vertex and index data.
	if(this->total_available_GPU_mem_B != 0) // Set by NVidia drivers
	{
		vert_buf_allocator->use_VBO_size_B = this->total_available_GPU_mem_B / 16;
	}
	else if(this->total_available_GPU_VBO_mem_B != 0) // Set by AMD drivers
	{
		// NOTE: what's the relation between VBO mem available and total mem available?
		vert_buf_allocator->use_VBO_size_B = this->total_available_GPU_VBO_mem_B / 16;
	}
	else
		vert_buf_allocator->use_VBO_size_B = 64 * 1024 * 1024; // A reasonably small size, needs to work well for weaker GPUs


	// Work out if we are running in RenderDoc.  See https://renderdoc.org/docs/in_application_api.html
	// We do this so we can force the shader version directive when running in RenderDoc.
#if defined(_WIN32)
	if(GetModuleHandleA("renderdoc.dll") != NULL)
	{
		conPrint("Running in renderdoc!");
		running_in_renderdoc = true;
	}
#endif


	glClearColor(current_scene->background_colour.r, current_scene->background_colour.g, current_scene->background_colour.b, 1.f);

	glEnable(GL_DEPTH_TEST);	// Enable z-buffering
	glDisable(GL_CULL_FACE);	// Disable backface culling


	this->sphere_meshdata = MeshPrimitiveBuilding::makeSphereMesh(*vert_buf_allocator);
	this->line_meshdata = MeshPrimitiveBuilding::makeLineMesh(*vert_buf_allocator);
	this->cube_meshdata = MeshPrimitiveBuilding::makeCubeMesh(*vert_buf_allocator);
	this->unit_quad_meshdata = MeshPrimitiveBuilding::makeUnitQuadMesh(*vert_buf_allocator);
	this->sprite_quad_meshdata = MeshPrimitiveBuilding::makeSpriteQuad(*vert_buf_allocator);

	this->current_scene->env_ob->mesh_data = sphere_meshdata;

	const std::string gl_data_dir = data_dir + "/gl_data";

	try
	{
		// Make noise texture
		if(false)
		{
			Timer timer;
			const size_t W = 128;
			std::vector<float> data(W * W);
			float maxval = 0;
			float minval = 0;
			for(int y=0; y<W; ++y)
			for(int x=0; x<W; ++x)
			{
				float px = (float)x * (4.f / W);
				float py = (float)y * (4.f / W);
				const float v =  PerlinNoise::periodicNoise(px, py, /*period=*/4);
				const float normalised_v = 0.5f + 0.5f*v; // Map from [-1, 1] to [0, 1].
				minval = myMin(minval, normalised_v);
				maxval = myMax(maxval, normalised_v);
				data[y * W + x] = normalised_v;
			}
			printVar(minval);
			printVar(maxval);

			// EXRDecoder::saveImageToEXR(data.data(), W, W, 1, false, "noise.exr", "noise", EXRDecoder::SaveOptions());

			noise_tex = new OpenGLTexture(W, W, this, 
				ArrayRef<uint8>((const uint8*)data.data(), data.size() * sizeof(float)), 
				OpenGLTextureFormat::Format_Greyscale_Float, OpenGLTexture::Filtering_Fancy);

			conPrint("noise_tex creation took " + timer.elapsedString());
		}

		// Make FBM texture
		{
			Timer timer;
			const size_t W = 1024;
			fbm_imagemap = new ImageMapFloat(W, W, 1);

			glare::TaskManager& manager = *this->main_task_manager;
			const size_t num_tasks = myMax<size_t>(1, manager.getNumThreads());
			const size_t num_rows_per_task = Maths::roundedUpDivide(W, num_tasks);

			glare::TaskGroupRef group = new glare::TaskGroup();
			group->tasks.resize(num_tasks);

			for(size_t t=0; t<num_tasks; ++t)
			{
				BuildFBMNoiseTask* task = new BuildFBMNoiseTask();
				task->imagemap = fbm_imagemap;
				task->W = W;
				task->begin_y = (int)myMin(t       * num_rows_per_task, W);
				task->end_y   = (int)myMin((t + 1) * num_rows_per_task, W);
				group->tasks[t] = task;
			}
			manager.runTaskGroup(group);

			// EXRDecoder::saveImageToEXR(fbm_imagemap->getData(), W, W, 1, false, "fbm.exr", "noise", EXRDecoder::SaveOptions());

			if(float_texture_filtering_support)
			{
				conPrint("Using float FBM GPU texture");
				fbm_tex = new OpenGLTexture(W, W, this, ArrayRef<uint8>((const uint8*)fbm_imagemap->getData(), fbm_imagemap->numPixels() * sizeof(float)),
					OpenGLTextureFormat::Format_Greyscale_Float, OpenGLTexture::Filtering_Fancy);
			}
			else
			{
				conPrint("Using uint8 FBM GPU texture");

				// Convert to something we do support
				ImageMapUInt8 new_map(W, W, 1);
				for(size_t i=0; i<W*W; ++i)
					new_map.getPixel(i)[0] = (uint8)(myMax(0.f, fbm_imagemap->getPixel(i)[0] * 255.01f));

				fbm_tex = new OpenGLTexture(W, W, this, ArrayRef<uint8>(new_map.getData(), new_map.getDataSizeB()),
					OpenGLTextureFormat::Format_Greyscale_Uint8, OpenGLTexture::Filtering_Fancy);
			}

			conPrint("fbm_tex creation took " + timer.elapsedString());
		}

		// Make the 3D noise volumes the volumetric cloud raymarch shapes its clouds from.
		if(settings.volumetric_clouds_support)
		{
			this->cloud_shape_tex  = CloudNoise::buildShapeTexture (this, *this->main_task_manager);
			this->cloud_detail_tex = CloudNoise::buildDetailTexture(this, *this->main_task_manager);

			// Lat-long map of the clouds by direction, for reflections.  Its resolution is independent of the
			// window size.  The theta axis is warped towards the horizon (see cloudEnvMapThetaForV()), which is
			// the only part of it reflections off near-horizontal water ever read.
			this->cloud_env_texture = new OpenGLTexture(512, 256, this,
				ArrayRef<uint8>(), // data
				OpenGLTextureFormat::Format_RGBA_Linear_Half,
				OpenGLTexture::Filtering_Bilinear,
				OpenGLTexture::Wrapping_Repeat, // Wraps in phi.
				false, // has_mipmaps
				/*MSAA_samples=*/1
			);
			this->cloud_env_texture->setTWrappingEnabled(false); // Clamp in theta, so the poles don't wrap onto each other.
			this->cloud_env_texture->setDebugName("cloud env map");

			this->cloud_env_framebuffer = new FrameBuffer();
			this->cloud_env_framebuffer->attachTexture(*this->cloud_env_texture, GL_COLOR_ATTACHMENT0);
		}

		// Load blue noise texture
		{
			const std::string blue_noise_map_path = gl_data_dir + "/HDR_RGBA_0.png";
			Reference<Map2D> blue_noise_map = ImFormatDecoder::decodeImage(".", blue_noise_map_path);

			// Convert to floating point. TODO: optimise
			runtimeCheck(blue_noise_map.downcastToPtr<ImageMapUInt16>());
			ImageMapFloatRef float_map = new ImageMapFloat(blue_noise_map->getMapWidth(), blue_noise_map->getMapHeight(), blue_noise_map->numChannels());
			for(size_t i=0; i<float_map->getDataSize(); ++i)
				float_map->getData()[i] = blue_noise_map.downcastToPtr<ImageMapUInt16>()->getData()[i] * (1 / 65535.f);


			TextureParams params;
			params.filtering = OpenGLTexture::Filtering_Nearest;
			params.wrapping = OpenGLTexture::Wrapping_Repeat;
			params.allow_compression = false;
			params.use_sRGB = false;
			params.use_mipmaps = false;
			params.convert_float_to_half = false;
			this->blue_noise_tex = getOrLoadOpenGLTextureForMap2D(OpenGLTextureKey(blue_noise_map_path), *float_map, params);
		}

		{
			ImageMapUInt8Ref dummy_black_tex_map = new ImageMapUInt8(1, 1, 1);
			dummy_black_tex_map->getPixel(0, 0)[0] = 0;
			this->dummy_black_tex = getOrLoadOpenGLTextureForMap2D(OpenGLTextureKey("__dummy_black_tex__"), *dummy_black_tex_map);

			// bindTexturesForPhongProg() only binds the textures a material has, but the phong shader declares samplers for all
			// the phong texture units, and WebGL warns on every draw for a declared sampler with no texture bound.  So start
			// the 2D phong units off with the dummy texture.  The combined array unit is a sampler2DArray, which can't use it.
			for(int unit=DIFFUSE_TEXTURE_UNIT_INDEX; unit<COMBINED_ARRAY_TEXTURE_UNIT_INDEX; ++unit)
				bindTextureToTextureUnit(*this->dummy_black_tex, unit);
		}

		{
			const uint8 black_texel[3] = { 0, 0, 0 };
			this->dummy_black_array_tex = new OpenGLTexture(1, 1, this, ArrayRef<uint8>(black_texel, 3), OpenGLTextureFormat::Format_SRGB_Uint8, OpenGLTexture::Filtering_Nearest,
				OpenGLTexture::Wrapping_Repeat, /*has_mipmaps=*/false, /*MSAA_samples=*/-1, /*num_array_images=*/1);
		}

		{
			// 1x1 PCF depth texture for unbound sampler2DShadow units (e.g. static_depth_tex when settings.static_shadow_maps is false).
			// sampler2DShadow requires a depth texture with GL_COMPARE_REF_TO_TEXTURE, so dummy_black_tex cannot be used.
			this->dummy_depth_tex = new OpenGLTexture(1, 1, this, ArrayRef<uint8>(), OpenGLTextureFormat::Format_Depth_Uint16, OpenGLTexture::Filtering_PCF,
				OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false);
			bindTextureToTextureUnit(*this->dummy_depth_tex, DEPTH_TEX_TEXTURE_UNIT_INDEX);
			bindTextureToTextureUnit(*this->dummy_depth_tex, STATIC_DEPTH_TEX_TEXTURE_UNIT_INDEX);
		}


		const bool is_intel_vendor = openglDriverVendorIsIntel();
		const bool is_ati_vendor   = openglDriverVendorIsATI();

		// Build light data buffer.  We will use a SSBO on non-mac, and a UBO on mac, since it doesn't support OpenGL 4.3 for SSBOs.
		// Intel drivers seem to choke on std430 layouts, see https://github.com/RPCS3/rpcs3/issues/12285
		// So don't try to use SSBOs (which use the std430 layout) on Intel.
		const bool working_SSBO_support = GL_ARB_shader_storage_buffer_object_support && !is_intel_vendor;
		if(working_SSBO_support)
		{
			light_buffer = new SSBO();
			const size_t light_buf_items = 1 << 14;
			light_buffer->allocate(sizeof(LightGPUData) * light_buf_items, /*map_memory=*/false);

			for(size_t i=0; i<light_buf_items; ++i)
				light_free_indices.insert((int)i);
		}
		else
		{
			light_ubo = new UniformBufOb();
			const size_t light_buf_items = 256;
			light_ubo->allocate(sizeof(LightGPUData) * light_buf_items);

			for(size_t i=0; i<light_buf_items; ++i)
				light_free_indices.insert((int)i);
		}

#ifdef OSX
		const bool is_intel_on_mac = is_intel_vendor;
#else
		const bool is_intel_on_mac = false;
#endif
		if(is_intel_on_mac)
			settings.shadow_mapping = false; // Shadow mapping with Intel drivers on Mac just seems to cause crashes, so disable shadow mapping.

		// Don't use bindless textures with Intel drivers/GPUs, they don't seem to work properly.  (Deadstock was having issues with textures being seemingly randomly assigned)
		// On ATI/AMD, allocating and making a sufficient number of bindless textures resident goes over a severe performance cliff at 1000. See https://x.com/NickChapmn/status/2132817463717089483
		// Avoid this cliff by just not using them.
		use_bindless_textures = settings.allow_bindless_textures && GL_ARB_bindless_texture_support && !is_intel_vendor && !is_ati_vendor;


		use_reverse_z = clip_control_support;


#if !defined(OSX) && !defined(EMSCRIPTEN)
		
		// Keep per-object data GPU-resident if we can use SSBOs
		if(working_SSBO_support)
			ob_data_gpu_resident = true;

		// Keep material data (and joint matrices) GPU-resident as well if we can use SSBOs.
		// With bindless textures, the texture handles are in the material data.  Without, textures are bound to texture units for each draw.
		if(working_SSBO_support)
		{
			assert(ob_data_gpu_resident);
			use_ob_and_mat_data_gpu_resident = true;
		}

		// Use multi-draw-indirect if allowed in the options and if supported.
		// Our multi-draw-indirect code uses GPU-resident object and material data, bindless textures (since textures can't be bound between the draws of one call),
		// and gl_DrawID, which requires GLSL 4.60 (or ARB_shader_draw_parameters)
		if(settings.allow_multi_draw_indirect && gl3wIsSupported(4, 6) && use_ob_and_mat_data_gpu_resident && use_bindless_textures)
			use_multi_draw_indirect = true;
#endif

		// We will use the 'oct24' format for encoding normals, see 'A Survey of Efficient Representations for Independent Unit Vectors', section 3.3.
		// Use an integer format, so that MSAA downsampling gives valid normals.
		// 
		// Format_RGB_Integer_Uint8 (GL_RGB8UI) isn't supported as a renderbuffer format in OpenGL ES (see https://registry.khronos.org/OpenGL-Refpages/es3.0/html/glRenderbufferStorage.xhtml),
		// so use GL_RGB8AUI, which is supported in OpenGL ES.
		// However, "GL_INVALID_OPERATION is generated if internalformat is a signed or unsigned integer format and samples is greater than 0.", so we can't use an integer format with MSAA in OpenGL ES.
		// 
		// Int formats also doesn't work properly on Apple machines. (shader doesn't output anything, just black output)
#if EMSCRIPTEN
		normal_texture_is_uint = (settings.msaa_samples <= 1); // Only use if MSAA is off.
#elif defined(__APPLE__)
		normal_texture_is_uint = false;
#else
		normal_texture_is_uint = true;
#endif

		// On OS X, we can't just not define things, we need to define them as zero or we get GLSL syntax errors.
		preprocessor_defines += "#define SHADOW_MAPPING " + (settings.shadow_mapping ? std::string("1") : std::string("0")) + "\n";
		preprocessor_defines += "#define NUM_DEPTH_TEXTURES " + (settings.shadow_mapping ? toString(ShadowMapping::numDynamicDepthTextures() + ShadowMapping::numStaticDepthTextures()) : std::string("0")) + "\n";
		preprocessor_defines += "#define NUM_DYNAMIC_DEPTH_TEXTURES " + (settings.shadow_mapping ? toString(ShadowMapping::numDynamicDepthTextures()) : std::string("0")) + "\n";
		preprocessor_defines += "#define NUM_STATIC_DEPTH_TEXTURES " + (settings.shadow_mapping ? toString(ShadowMapping::numStaticDepthTextures()) : std::string("0")) + "\n";
		preprocessor_defines += "#define DEPTH_TEXTURE_SCALE_MULT " + (settings.shadow_mapping ? doubleLiteralString(ShadowMapping::getDynamicDepthTextureScaleMultiplier()) : std::string("1.0")) + "\n";
		preprocessor_defines += "#define STATIC_SHADOW_MAPS " + ((settings.shadow_mapping && settings.static_shadow_maps) ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define DEPTH_FOG " + (settings.depth_fog ? std::string("1") : std::string("0")) + "\n";
		
		preprocessor_defines += "#define RENDER_SKY_AND_CLOUD_REFLECTIONS " + (settings.render_sun_and_clouds ? std::string("1") : std::string("0")) + "\n";
		preprocessor_defines += "#define RENDER_SUN_AND_SKY " + (settings.render_sun_and_clouds ? std::string("1") : std::string("0")) + "\n";
		preprocessor_defines += "#define RENDER_CLOUD_SHADOWS " + (settings.render_sun_and_clouds ? std::string("1") : std::string("0")) + "\n";
		preprocessor_defines += "#define UNDERWATER_CAUSTICS " + (settings.render_water_caustics ? std::string("1") : std::string("0")) + "\n";
		preprocessor_defines += "#define DRAW_AURORA " + (draw_aurora ? std::string("1") : std::string("0")) + "\n";

		// static_cascade_blending causes a white-screen error on many Intel GPUs.
		const bool static_cascade_blending = !is_intel_vendor;
		preprocessor_defines += "#define DO_STATIC_SHADOW_MAP_CASCADE_BLENDING " + (static_cascade_blending ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define USE_BINDLESS_TEXTURES " + (use_bindless_textures ? std::string("1") : std::string("0")) + "\n";
		
		preprocessor_defines += "#define USE_MULTIDRAW_ELEMENTS_INDIRECT " + (use_multi_draw_indirect ? std::string("1") : std::string("0")) + "\n";
		
		preprocessor_defines += "#define OB_AND_MAT_DATA_GPU_RESIDENT " + (use_ob_and_mat_data_gpu_resident ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define OB_DATA_GPU_RESIDENT " + (ob_data_gpu_resident ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define USE_SSBOS " + (light_buffer.nonNull() ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define DO_POST_PROCESSING " + (settings.render_to_offscreen_renderbuffers ? std::string("1") : std::string("0")) + "\n";
		const bool do_screenspace_refl_and_refr = settings.screenspace_refl_and_refr && settings.render_to_offscreen_renderbuffers; // Screenspace reflections require rendering to offscreen buffers.
		preprocessor_defines += "#define WATER_DO_SCREENSPACE_REFL_AND_REFR " + (do_screenspace_refl_and_refr ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define USE_REVERSE_Z " + (use_reverse_z ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define ORDER_INDEPENDENT_TRANSPARENCY " + (use_order_indep_transparency ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define NORMAL_TEXTURE_IS_UINT " + (normal_texture_is_uint ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define SSAO_SUPPORT " + (settings.ssao_support ? std::string("1") : std::string("0")) + "\n";

		preprocessor_defines += "#define IRRADIANCE_PROBES_SUPPORT " + (settings.irradiance_probes_support ? std::string("1") : std::string("0")) + "\n";


		// Tells the sky shader to leave the cumulus layer to the volumetric cloud pass, so the two don't both draw it.
		preprocessor_defines += "#define VOLUMETRIC_CLOUDS " + (settings.volumetric_clouds_support ? std::string("1") : std::string("0")) + "\n";

		if(settings.irradiance_probes_support)
		{
			// Create the probe atlas before the defines are finalised: frag_utils.glsl does tile addressing with
			// PROBE_* defines, so the atlas layout has to be known at shader build time.
			this->irradiance_probes = new IrradianceProbes(/*grid dims=*/16, 16, 8, /*grid spacing (m)=*/1.f);
			this->irradiance_probes->allocateGLResources(this);
			preprocessor_defines += irradiance_probes->getShaderPreprocessorDefines();
		}

		if(use_bindless_textures)
			preprocessor_defines += "#extension GL_ARB_bindless_texture : require\n";

#if defined(OSX) || defined(EMSCRIPTEN)
		this->binding_point_layout_qualifier_support = false;
#else
		this->binding_point_layout_qualifier_support = gl3wIsSupported(4, 2); // See https://wikis.khronos.org/opengl/Layout_Qualifier_(GLSL)#Binding_points
#endif
		if(this->binding_point_layout_qualifier_support)
			preprocessor_defines += 
				"#define UBO_LAYOUT(n)     layout(std140, binding = n)\n"
				"#define SSBO_LAYOUT(n)    layout(std430, binding = n)\n"
				"#define SAMPLER_LAYOUT(n) layout(binding = n)\n";
		else
			preprocessor_defines += 
				"#define UBO_LAYOUT(n)     layout(std140)\n"
				"#define SSBO_LAYOUT(n)    layout(std430)\n"
				"#define SAMPLER_LAYOUT(n) \n";

		preprocessor_defines += "#define PHONG_UBO_BINDING_POINT_INDEX                    "; preprocessor_defines += toString(PHONG_UBO_BINDING_POINT_INDEX)                     + "\n";
		preprocessor_defines += "#define SHARED_VERT_UBO_BINDING_POINT_INDEX              "; preprocessor_defines += toString(SHARED_VERT_UBO_BINDING_POINT_INDEX)               + "\n";
		preprocessor_defines += "#define PER_OBJECT_VERT_UBO_BINDING_POINT_INDEX          "; preprocessor_defines += toString(PER_OBJECT_VERT_UBO_BINDING_POINT_INDEX)           + "\n";
		preprocessor_defines += "#define DEPTH_UNIFORM_UBO_BINDING_POINT_INDEX            "; preprocessor_defines += toString(DEPTH_UNIFORM_UBO_BINDING_POINT_INDEX)             + "\n";
		preprocessor_defines += "#define MATERIAL_COMMON_UBO_BINDING_POINT_INDEX          "; preprocessor_defines += toString(MATERIAL_COMMON_UBO_BINDING_POINT_INDEX)           + "\n";

		preprocessor_defines += "#define JOINT_MATRICES_UBO_BINDING_POINT_INDEX           "; preprocessor_defines += toString(JOINT_MATRICES_UBO_BINDING_POINT_INDEX)            + "\n";
		preprocessor_defines += "#define OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX "; preprocessor_defines += toString(OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX)  + "\n";
		preprocessor_defines += "#define FOG_SETTINGS_UBO_BINDING_POINT_INDEX             "; preprocessor_defines += toString(FOG_SETTINGS_UBO_BINDING_POINT_INDEX)              + "\n";
		preprocessor_defines += "#define CLOUD_SETTINGS_UBO_BINDING_POINT_INDEX           "; preprocessor_defines += toString(CLOUD_SETTINGS_UBO_BINDING_POINT_INDEX)            + "\n";

		preprocessor_defines += "#define LIGHT_DATA_SSBO_BINDING_POINT_INDEX              "; preprocessor_defines += toString(LIGHT_DATA_SSBO_BINDING_POINT_INDEX)               + "\n";
		preprocessor_defines += "#define PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX        "; preprocessor_defines += toString(PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX)         + "\n";
		preprocessor_defines += "#define PHONG_DATA_SSBO_BINDING_POINT_INDEX              "; preprocessor_defines += toString(PHONG_DATA_SSBO_BINDING_POINT_INDEX)               + "\n";
		preprocessor_defines += "#define OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX      "; preprocessor_defines += toString(OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX)       + "\n";
		preprocessor_defines += "#define JOINT_MATRICES_SSBO_BINDING_POINT_INDEX          "; preprocessor_defines += toString(JOINT_MATRICES_SSBO_BINDING_POINT_INDEX)           + "\n";
		preprocessor_defines += "#define DATA_UPDATES_SSBO_BINDING_POINT_INDEX            "; preprocessor_defines += toString(DATA_UPDATES_SSBO_BINDING_POINT_INDEX)             + "\n";


		int use_glsl_version = 330;
#if !defined(OSX) && !defined(EMSCRIPTEN)
		if(gl3wIsSupported(4, 3))
			use_glsl_version = 430; // 4.30 is required for SSBO
		else if(gl3wIsSupported(4, 2))
			use_glsl_version = 420;
		// Not entirely sure which GLSL version the GL_ARB_bindless_texture extension requires, it seems to be 4.0.0 though. (https://www.khronos.org/registry/OpenGL/extensions/ARB/ARB_bindless_texture.txt)

		// gl_DrawID requires GLSL 4.60 or ARB_shader_draw_parameters (https://www.khronos.org/opengl/wiki/Built-in_Variable_(GLSL))
		if(use_multi_draw_indirect)
			use_glsl_version = 460;
#endif

#if defined(EMSCRIPTEN)
		this->version_directive = "#version 300 es"; // WebGL 2 uses OpenGL ES 3.0, which uses GLSL v3.00.
#else
		this->version_directive = "#version " + toString(use_glsl_version) + " core";
#endif

		if(ob_data_gpu_resident)
		{
			// Allocate per_ob_vert_data_buffer
			per_ob_vert_data_buffer = new SSBO();
			const size_t num_items = 1 << 14;
			per_ob_vert_data_buffer->allocate(sizeof(PerObjectVertUniforms) * num_items, /*map_memory=*/false);

			for(size_t i=0; i<num_items; ++i)
				per_ob_vert_data_free_indices.insert((int)i);
		}

		if(use_ob_and_mat_data_gpu_resident)
		{
			// Allocate phong_buffer (material info)
			{
				phong_buffer = new SSBO();
				const size_t num_items = 1 << 16;
				phong_buffer->allocate(sizeof(PhongUniforms) * num_items, /*map_memory=*/false);

				for(size_t i=0; i<num_items; ++i)
					phong_buffer_free_indices.insert((int)i);
			}

			// Allocate joint matrices SSBO
			{
				joint_matrices_ssbo = new SSBO();
				const size_t num_items = 1 << 14;
				joint_matrices_ssbo->allocate(sizeof(Matrix4f) * num_items, /*map_memory=*/false);
				joint_matrices_allocator = new glare::BestFitAllocator(num_items);
			}
		}


#if MULTIPLE_PHONG_UNIFORM_BUFS_SUPPORT
		const size_t num_phong_uniform_buf_obs = settings.use_multiple_phong_uniform_bufs ? 64 : 1;
		for(size_t i=0; i<num_phong_uniform_buf_obs; ++i)
		{
			phong_uniform_buf_obs[i] = new UniformBufOb();
			phong_uniform_buf_obs[i]->allocate(sizeof(PhongUniforms));
		}
#else
		phong_uniform_buf_ob = new UniformBufOb();
		phong_uniform_buf_ob->allocate(sizeof(PhongUniforms));
#endif

		material_common_uniform_buf_ob = new UniformBufOb();
		material_common_uniform_buf_ob->allocate(sizeof(MaterialCommonUniforms));

		shared_vert_uniform_buf_ob = new UniformBufOb();
		shared_vert_uniform_buf_ob->allocate(sizeof(SharedVertUniforms));

		per_object_vert_uniform_buf_ob = new UniformBufOb();
		per_object_vert_uniform_buf_ob->allocate(sizeof(PerObjectVertUniforms));

		depth_uniform_buf_ob = new UniformBufOb();
		depth_uniform_buf_ob->allocate(sizeof(DepthUniforms));

		joint_matrices_buf_ob = new UniformBufOb();
		joint_matrices_buf_ob->allocate(sizeof(Matrix4f) * max_num_joint_matrices_per_ob);

		ob_joint_and_mat_indices_uniform_buf_ob = new UniformBufOb();
		ob_joint_and_mat_indices_uniform_buf_ob->allocate(sizeof(ObJointAndMatIndicesStruct));

		fog_settings_uniform_buf_ob = new UniformBufOb();
		fog_settings_uniform_buf_ob->allocate(sizeof(FogGPUSettings));

		if(settings.volumetric_clouds_support)
		{
			cloud_settings_uniform_buf_ob = new UniformBufOb();
			cloud_settings_uniform_buf_ob->allocate(sizeof(CloudGPUSettings));
		}


#if MULTIPLE_PHONG_UNIFORM_BUFS_SUPPORT
		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/PHONG_UBO_BINDING_POINT_INDEX, this->phong_uniform_buf_obs[0]->handle);
		this->current_bound_phong_uniform_buf_ob_index = 0;
#else
		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/PHONG_UBO_BINDING_POINT_INDEX, this->phong_uniform_buf_ob->handle);
#endif

		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/SHARED_VERT_UBO_BINDING_POINT_INDEX, this->shared_vert_uniform_buf_ob->handle);
		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/PER_OBJECT_VERT_UBO_BINDING_POINT_INDEX, this->per_object_vert_uniform_buf_ob->handle);
		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/DEPTH_UNIFORM_UBO_BINDING_POINT_INDEX, this->depth_uniform_buf_ob->handle);
		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/MATERIAL_COMMON_UBO_BINDING_POINT_INDEX, this->material_common_uniform_buf_ob->handle);
		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/JOINT_MATRICES_UBO_BINDING_POINT_INDEX, this->joint_matrices_buf_ob->handle);
		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX, this->ob_joint_and_mat_indices_uniform_buf_ob->handle);
		glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/FOG_SETTINGS_UBO_BINDING_POINT_INDEX, this->fog_settings_uniform_buf_ob->handle);
		if(cloud_settings_uniform_buf_ob.nonNull())
			glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/CLOUD_SETTINGS_UBO_BINDING_POINT_INDEX, this->cloud_settings_uniform_buf_ob->handle);

		if(light_buffer.nonNull())
		{
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/LIGHT_DATA_SSBO_BINDING_POINT_INDEX, this->light_buffer->handle);
		}
		else
		{
			assert(light_ubo.nonNull());
			glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/LIGHT_DATA_UBO_BINDING_POINT_INDEX, this->light_ubo->handle);
		}

		if(ob_data_gpu_resident)
		{
			// Bind per-object vert data SSBO
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX, this->per_ob_vert_data_buffer->handle);
		}

		if(use_ob_and_mat_data_gpu_resident)
		{
			// Bind joint matrices SSBO
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/JOINT_MATRICES_SSBO_BINDING_POINT_INDEX, this->joint_matrices_ssbo->handle);

			// Bind phong data SSBO
			glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/PHONG_DATA_SSBO_BINDING_POINT_INDEX, this->phong_buffer->handle);

			if(use_multi_draw_indirect)
			{
#if USE_DRAW_INDIRECT_BUFFER_FOR_MDI
				draw_indirect_buffer = new DrawIndirectBuffer();
				draw_indirect_buffer->allocate(sizeof(DrawElementsIndirectCommand) * MAX_BUFFERED_DRAW_COMMANDS/* * 3*/); // For circular buffer use, allocate an extra factor of space (3) in the buffer.
				draw_indirect_buffer->unbind();
#endif

#if USE_CIRCULAR_BUFFERS_FOR_MDI
				draw_indirect_buffer->bind();
				draw_indirect_circ_buf.init(
					glMapBufferRange(GL_DRAW_INDIRECT_BUFFER, /*offset=*/0, /*length=*/draw_indirect_buffer->byteSize(), GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT),
					draw_indirect_buffer->byteSize()
				);
				draw_indirect_buffer->unbind();
#endif

				draw_commands_buffer.resizeNoCopy(MAX_BUFFERED_DRAW_COMMANDS);

				ob_and_mat_indices_ssbo = new SSBO();
				ob_and_mat_indices_ssbo->allocate((sizeof(int) * OB_AND_MAT_INDICES_STRIDE) * MAX_BUFFERED_DRAW_COMMANDS, /*map_memory=*/false);
				//ob_and_mat_indices_ssbo->allocateForMapping((sizeof(int) * 4) * MAX_BUFFERED_DRAW_COMMANDS * 3);
				glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX, this->ob_and_mat_indices_ssbo->handle);

				ob_and_mat_indices_buffer.resizeNoCopy(OB_AND_MAT_INDICES_STRIDE * MAX_BUFFERED_DRAW_COMMANDS);

#if USE_CIRCULAR_BUFFERS_FOR_MDI
				ob_and_mat_indices_ssbo->bind();
				ob_and_mat_indices_circ_buf.init(
					glMapBufferRange(GL_SHADER_STORAGE_BUFFER, /*offset=*/0, /*length=*/ob_and_mat_indices_ssbo->byteSize(), GL_MAP_WRITE_BIT | GL_MAP_PERSISTENT_BIT),
					ob_and_mat_indices_ssbo->byteSize()
				);

				GLint alignment;
				glGetIntegerv(GL_SHADER_STORAGE_BUFFER_OFFSET_ALIGNMENT, &alignment);
				printVar(alignment);
#endif
			} // end if(use_multi_draw_indirect)
		}


		buildPrograms();


		//terrain_system = new TerrainSystem();
		//terrain_system->init(*this, /*campos=*/Vec3d(0,0,2));

		if(settings.shadow_mapping)
		{
			{
				clear_buf_overlay_ob =  new OverlayObject();
				clear_buf_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, 0, -0.9999f);
				clear_buf_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f, 0.2f, 0.2f);
				clear_buf_overlay_ob->material.shader_prog = this->clear_prog;
				clear_buf_overlay_ob->mesh_data = this->unit_quad_meshdata;
			}

		//	if(false)
		//	{
		//		// Add overlay quads to preview depth maps, for debugging.  NOTE: doesn't really work with PCF texture types.
		//
		//		{
		//			OverlayObjectRef tex_preview_overlay_ob =  new OverlayObject();
		//
		//			tex_preview_overlay_ob->ob_to_world_matrix = Matrix4f::uniformScaleMatrix(0.95f) * Matrix4f::translationMatrix(-1, 0, 0);
		//
		//			tex_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
		//			tex_preview_overlay_ob->material.shader_prog = this->overlay_prog;
		//
		//			tex_preview_overlay_ob->material.albedo_texture = shadow_mapping->dynamic_depth_tex; // static_depth_tex[0];
		//
		//			tex_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
		//
		//			addOverlayObject(tex_preview_overlay_ob);
		//		}
		//		{
		//			OverlayObjectRef tex_preview_overlay_ob =  new OverlayObject();
		//
		//			tex_preview_overlay_ob->ob_to_world_matrix = Matrix4f::uniformScaleMatrix(0.95f) * Matrix4f::translationMatrix(0, 0, 0);
		//
		//			tex_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
		//			tex_preview_overlay_ob->material.shader_prog = this->overlay_prog;
		//
		//			tex_preview_overlay_ob->material.albedo_texture = shadow_mapping->static_depth_tex[1];
		//
		//			tex_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
		//
		//			addOverlayObject(tex_preview_overlay_ob);
		//		}
		//	}
		}

		// TEMP: preview prepass output (prepass_colour_copy_texture)
		if(false)
		{
			{
				OverlayObjectRef texture_debug_preview_overlay_ob =  new OverlayObject();
				texture_debug_preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-0.95f, 0.4f, 0) * Matrix4f::uniformScaleMatrix(0.6f);
				texture_debug_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
				texture_debug_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
				texture_debug_preview_overlay_ob->material.shader_prog = this->overlay_prog;

				texture_debug_preview_overlay_obs.push_back(texture_debug_preview_overlay_ob);

				addOverlayObject(texture_debug_preview_overlay_ob);
			}

			{
				OverlayObjectRef texture_debug_preview_overlay_ob =  new OverlayObject();
				texture_debug_preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-0.95f, -0.2f, 0) * Matrix4f::uniformScaleMatrix(0.6f);
				texture_debug_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
				texture_debug_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
				texture_debug_preview_overlay_ob->material.shader_prog = this->overlay_prog;

				texture_debug_preview_overlay_obs.push_back(texture_debug_preview_overlay_ob);

				addOverlayObject(texture_debug_preview_overlay_ob);
			}

			// Preview prepass_normal_copy_texture
			{
				OverlayObjectRef texture_debug_preview_overlay_ob =  new OverlayObject();
				texture_debug_preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-0.3f, 0.4f, 0) * Matrix4f::uniformScaleMatrix(0.6f);
				texture_debug_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
				texture_debug_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
				texture_debug_preview_overlay_ob->material.shader_prog = this->overlay_prog;

				texture_debug_preview_overlay_obs.push_back(texture_debug_preview_overlay_ob);

				addOverlayObject(texture_debug_preview_overlay_ob);
			}

			{
				OverlayObjectRef texture_debug_preview_overlay_ob =  new OverlayObject();
				texture_debug_preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0.35f, 0.4f, 0) * Matrix4f::uniformScaleMatrix(0.6f);
				texture_debug_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
				texture_debug_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
				texture_debug_preview_overlay_ob->material.shader_prog = this->overlay_prog;

				texture_debug_preview_overlay_obs.push_back(texture_debug_preview_overlay_ob);

				addOverlayObject(texture_debug_preview_overlay_ob);
			}

			// Create marker crosshair on second image to right
			{
				OverlayObjectRef texture_debug_preview_overlay_ob =  new OverlayObject();
				texture_debug_preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-0.3f + 0.3f, 0.4f + 0.3f, -0.1f) * Matrix4f::uniformScaleMatrix(0.005f);
				texture_debug_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
				texture_debug_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f, 0.f, 0.f);
				texture_debug_preview_overlay_ob->material.shader_prog = this->overlay_prog;

				texture_debug_preview_overlay_obs.push_back(texture_debug_preview_overlay_ob);

				addOverlayObject(texture_debug_preview_overlay_ob);
			}

			//{
			//	OverlayObjectRef texture_debug_preview_overlay_ob =  new OverlayObject();
			//	texture_debug_preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0.35f, -0.2f, 0) * Matrix4f::uniformScaleMatrix(0.6f);
			//	texture_debug_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
			//	texture_debug_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
			//	texture_debug_preview_overlay_ob->material.shader_prog = this->overlay_prog;
			//
			//	texture_debug_preview_overlay_obs.push_back(texture_debug_preview_overlay_ob);
			//
			//	addOverlayObject(texture_debug_preview_overlay_ob);
			//}
		}

		// Create crosshair marker
		if(false)
		{
			crosshair_overlay_ob =  new OverlayObject();
			crosshair_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, 0, 0) * Matrix4f::uniformScaleMatrix(0.005f) * Matrix4f::translationMatrix(-0.5f, -0.5f, 0);
			crosshair_overlay_ob->mesh_data = this->unit_quad_meshdata;
			crosshair_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f, 0.f, 0.f);
			crosshair_overlay_ob->material.shader_prog = this->overlay_prog;

			addOverlayObject(crosshair_overlay_ob);
		}

		if(true)
		{
			// Create large tex overlay
			{
				large_debug_overlay_ob =  new OverlayObject();
				large_debug_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-1.f, -1.f, 0) * Matrix4f::uniformScaleMatrix(2.f);
				large_debug_overlay_ob->mesh_data = this->unit_quad_meshdata;
				large_debug_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
				large_debug_overlay_ob->material.shader_prog = this->overlay_prog;
				
				large_debug_overlay_ob->draw = false;

				addOverlayObject(large_debug_overlay_ob);
			}
		}


		// Outline stuff
		{
			outline_edge_mat.albedo_linear_rgb = toLinearSRGB(Colour3f(0.9f, 0.2f, 0.2f));
			outline_edge_mat.shader_prog = this->overlay_prog;

			outline_quad_meshdata = this->unit_quad_meshdata;
		}


		// Change clip space z range from [-1, 1] to [0, 1], in order to improve z-buffer precision.
		// See https://nlguillemot.wordpress.com/2016/12/07/reversed-z-in-opengl/
		// and https://developer.nvidia.com/content/depth-precision-visualized
#if !defined(OSX)
		if(use_reverse_z)
			glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
#endif

#if !defined(EMSCRIPTEN) // WebGL doesn't have multisample toggling.
		if(settings.msaa_samples <= 1)
			glDisable(GL_MULTISAMPLE); // The initial value for GL_MULTISAMPLE is GL_TRUE.
#endif

#if BUILD_TESTS && !defined(EMSCRIPTEN)
		{
			FileWatcherThread::WatchGroup group;
			group.dirs.push_back(FileWatcherThread::WatchDir(data_dir));
			for(size_t i=0; i<this->additional_shader_dirs.size(); ++i)
				group.dirs.push_back(FileWatcherThread::WatchDir(this->additional_shader_dirs[i]));

			group.on_change_func = [this]() { this->shaderFileChanged(); };

			FileWatcherThread::FileWatcherThreadArgs args;
			args.watch_groups.push_back(group);

			thread_manager.addThread(new FileWatcherThread(args));
		}
#endif

		init_succeeded = true;
	}
	catch(glare::Exception& e)
	{
		conPrint(e.what());
		this->initialisation_error_msg = e.what();
		init_succeeded = false;
	}

	TracyGpuContext
}


// Create OpenGL query objects if they have not already been created.
void OpenGLEngine::checkCreateProfilingQueries()
{
	assert(query_profiling_enabled);

	if(!this->dynamic_depth_draw_gpu_timer)
	{
		this->dynamic_depth_draw_gpu_timer = new Query();
		this->static_depth_draw_gpu_timer = new Query();
		this->draw_opaque_obs_gpu_timer = new Query();
		this->col_and_depth_pre_pass_gpu_timer = new Query();
		this->compute_ssao_gpu_timer = new Query();
		this->blur_ssao_gpu_timer = new Query();
		this->decal_copy_buffers_timer = new Query();
		this->draw_overlays_gpu_timer = new Query();
		this->bloom_gpu_timer = new Query();
		this->final_imaging_gpu_timer = new Query();
		this->fog_post_process_gpu_timer = new Query();
		this->draw_water_gpu_timer = new Query();

#if EMSCRIPTEN
		// Chrome/web doesn't support timestamp queries: https://codereview.chromium.org/1800383002
		this->buffered_total_timer = new BufferedTimeElapsedQuery();
#else
		this->start_query = new TimestampQuery();
		this->end_query   = new TimestampQuery();
		for(int i=0; i<NUM_GPU_SECTIONS; ++i)
			this->gpu_section_end_queries[i] = new TimestampQuery();
#endif
	}
}


const char* OpenGLEngine::getGPUSectionName(GPUSection section)
{
	switch(section)
	{
	case GPUSection_DataUpdates:					return "data updates, anims, probes";
	case GPUSection_AuroraAndCloudEnvMap:			return "aurora, cloud env map";
	case GPUSection_ShadowMaps:						return "shadow maps";
	case GPUSection_FramebufferSetup:				return "framebuffer setup";
	case GPUSection_OutlineTexture:					return "outline texture";
	case GPUSection_BackgroundEnvMap:				return "background env map";
	case GPUSection_PrePassAndSSAO:					return "pre-pass, SSAO";
	case GPUSection_OpaqueObs:						return "opaque obs";
	case GPUSection_AlphaPunchThroughObs:			return "alpha punch-through obs";
	case GPUSection_Water:							return "water";
	case GPUSection_Decals:							return "decals";
	case GPUSection_SplatClouds:					return "splat clouds";
	case GPUSection_AlphaBlendedObs:				return "alpha-blended obs";
	case GPUSection_TransparentObs:					return "transparent obs";
	case GPUSection_AlwaysVisibleObs:				return "always-visible obs";
	case GPUSection_Outlines:						return "outlines";
	case GPUSection_DownsizeSetup:					return "downsize setup";
	case GPUSection_OITCompositing:					return "OIT compositing";
	case GPUSection_VolumetricClouds:				return "volumetric clouds";
	case GPUSection_Fog:							return "fog";
	case GPUSection_DOFBlur:						return "DOF blur";
	case GPUSection_Bloom:							return "bloom";
	case GPUSection_FinalImaging:					return "final imaging";
	case GPUSection_UIOverlays:						return "UI overlays";
	case NUM_GPU_SECTIONS:							break;
	}
	assert(0);
	return "";
}


// Records the timestamp at the end of the given section, and of any skipped sections before it (which get zero time), so that each section's
// timestamp query is recorded exactly once per frame, keeping the queries' ring buffers in step with each other and with start_query.
void OpenGLEngine::endGPUSection(GPUSection section)
{
#if !EMSCRIPTEN
	if(query_profiling_enabled && current_scene->collect_stats && gpu_section_end_queries[0])
	{
		const double cpu_time = cpu_section_timer.elapsed();
		for(; next_gpu_section <= (int)section; ++next_gpu_section)
		{
			gpu_section_end_queries[next_gpu_section]->recordTimestamp();

			last_cpu_section_times[next_gpu_section] = cpu_time - cpu_section_begin_time;
			cpu_section_begin_time = cpu_time;
		}
	}
#endif
}


void OpenGLEngine::startAsyncLoadingData(AsyncTextureLoader* async_texture_loader_)
{
	ZoneScoped; // Tracy profiler

	async_texture_loader = async_texture_loader_;

	// Load water caustic texture.  This is a single array texture with one layer per animation frame.
	if(settings.render_water_caustics)
	{
		loading_handles.push_back(async_texture_loader->startLoadingTexture(/*local path=*/"/gl_data/caustics/caustics.basis", /*handler=*/this, TextureParams())); // TODO: hold onto result loading handle and cancel
	}
}


void OpenGLEngine::textureLoaded(Reference<OpenGLTexture> texture, const std::string& local_filename)
{
	// conPrint("OpenGLEngine::textureLoaded: " + local_filename);

	if(local_filename == "/gl_data/caustics/caustics.basis")
	{
		if(texture->getTextureTarget() != GL_TEXTURE_2D_ARRAY)
			conPrint("Caustic texture is not an array texture, caustics will be disabled.  It must be authored as a cBASISTexType2DArray basis file.");
		else
			water_caustics_texture = texture;
	}
	else
	{
		assert(0);
		conPrint("OpenGLEngine::textureLoaded(): Unknown texture: " + local_filename);
	}
}


std::string preprocessorDefsForKey(const ProgramKey& key)
{
	return 
		"#define ALPHA_TEST " + toString(key.alpha_test) + "\n" +
		"#define VERT_COLOURS " + toString(key.vert_colours) + "\n" +
		"#define INSTANCE_MATRICES " + toString(key.instance_matrices) + "\n" +
		"#define LIGHTMAPPING " + toString(key.lightmapping) + "\n" +
		"#define GENERATE_PLANAR_UVS " + toString(key.gen_planar_uvs) + "\n" +
		"#define DRAW_PLANAR_UV_GRID " + toString(key.draw_planar_uv_grid) + "\n" +
		"#define SKINNING " + toString(key.skinning) + "\n" +
		"#define IMPOSTER " + toString(key.imposter) + "\n" +
		"#define IMPOSTERABLE " + toString(key.imposterable) + "\n" +
		"#define USE_WIND_VERT_SHADER " + toString(key.use_wind_vert_shader) + "\n" + 
		"#define FANCY_DOUBLE_SIDED " + toString(key.fancy_double_sided) + "\n" + 
		"#define MATERIALISE_EFFECT " + toString(key.materialise_effect) + "\n" + 
		"#define BLOB_SHADOWS " + toString(1) + "\n" +
		"#define TERRAIN " + toString(key.terrain) + "\n" + 
		"#define DECAL " + toString(key.decal) + "\n" +
		"#define PARTICIPATING_MEDIA " + toString(key.participating_media) + "\n" +
		"#define VERT_TANGENTS " + toString(key.vert_tangents) + "\n" + 
		"#define SDF_TEXT " + toString(key.sdf_text) + "\n" +
		"#define COMBINED " + toString(key.combined) + "\n" +
		"#define POSITION_W_IS_OCT16_NORMAL " + toString(key.position_w_is_oct16_normal) + "\n";
}


void OpenGLEngine::buildPrograms()
{
	ZoneScoped; // Tracy profiler

	const std::string& use_shader_dir = this->shaders_dir;

	this->vert_utils_glsl = FileUtils::readEntireFileTextMode(use_shader_dir + "/vert_utils.glsl");
	this->frag_utils_glsl = FileUtils::readEntireFileTextMode(use_shader_dir + "/frag_utils.glsl");

	this->preprocessor_defines_with_common_vert_structs = preprocessor_defines;
	preprocessor_defines_with_common_vert_structs += FileUtils::readEntireFileTextMode(use_shader_dir + "/common_vert_structures.glsl");
	preprocessor_defines_with_common_vert_structs += vert_utils_glsl;

	if(settings.volumetric_clouds_support)
		this->cloud_march_glsl = FileUtils::readEntireFileTextMode(use_shader_dir + "/cloud_march.glsl");

	this->preprocessor_defines_with_common_frag_structs = preprocessor_defines;
	preprocessor_defines_with_common_frag_structs += FileUtils::readEntireFileTextMode(use_shader_dir + "/common_frag_structures.glsl");
	preprocessor_defines_with_common_frag_structs += frag_utils_glsl;

	//------------------------------------------- Build fallback progs -------------------------------------------
	// Will be used if we hit a shader compilation error later
	fallback_phong_prog       = getPhongProgram      (ProgramKey(ProgramKey::ProgramName_phong, ProgramKeyArgs()));
	fallback_transparent_prog = getTransparentProgram(ProgramKey(ProgramKey::ProgramName_transparent, ProgramKeyArgs()));

	//------------------------------------------- Build depth-draw prog -------------------------------------------
	if(settings.shadow_mapping)
		fallback_depth_prog       = getDepthDrawProgram  (ProgramKey(ProgramKey::ProgramName_depth, ProgramKeyArgs()));

	//------------------------------------------- Build env prog -------------------------------------------
	this->env_prog = buildEnvProgram();

	//------------------------------------------- Build overlay prog -------------------------------------------
	{
		const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_overlay, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc.
		overlay_prog = new OpenGLProgram(
			"overlay",
			new OpenGLShader(use_shader_dir + "/overlay_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
			new OpenGLShader(use_shader_dir + "/overlay_frag_shader.glsl", version_directive, key_defs + preprocessor_defines + frag_utils_glsl, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(overlay_prog);

		overlay_diffuse_colour_location		= overlay_prog->getUniformLocation("diffuse_colour");
		overlay_flags_location				= overlay_prog->getUniformLocation("overlay_flags");
		overlay_diffuse_tex_location		= overlay_prog->getUniformLocation("diffuse_tex");
		overlay_texture_matrix_location		= overlay_prog->getUniformLocation("texture_matrix");
		overlay_clip_min_coords_location	= overlay_prog->getUniformLocation("clip_min_coords");
		overlay_clip_max_coords_location	= overlay_prog->getUniformLocation("clip_max_coords");
	}

	//------------------------------------------- Build clear prog -------------------------------------------
	clear_prog = new OpenGLProgram(
		"clear",
		new OpenGLShader(use_shader_dir + "/clear_vert_shader.glsl", version_directive, preprocessor_defines, GL_VERTEX_SHADER),
		new OpenGLShader(use_shader_dir + "/clear_frag_shader.glsl", version_directive, preprocessor_defines, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(clear_prog);
		
	//------------------------------------------- Build outline (no skinning) prog -------------------------------------------
	{
		outline_prog_no_skinning = new OpenGLProgram(
			"outline_prog_no_skinning",
			new OpenGLShader(use_shader_dir + "/outline_vert_shader.glsl", version_directive, preprocessor_defines_with_common_vert_structs + "#define SKINNING 0\n", GL_VERTEX_SHADER),
			new OpenGLShader(use_shader_dir + "/outline_frag_shader.glsl", version_directive, preprocessor_defines                          + "#define SKINNING 0\n", GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(outline_prog_no_skinning);
		getUniformLocations(outline_prog_no_skinning); // Make sure any unused uniforms have their locations set to -1.

		if(!binding_point_layout_qualifier_support)
			bindUniformBlockToProgram(outline_prog_no_skinning, "SharedVertUniforms",		SHARED_VERT_UBO_BINDING_POINT_INDEX);
		bindPerObjectVertDataToProgram(outline_prog_no_skinning);

		outline_prog_no_skinning->uses_vert_uniform_buf_obs = true;
	}

	//------------------------------------------- Build outline (with skinning) prog -------------------------------------------
	{
		const std::string use_preprocessor_defines_vert = preprocessor_defines_with_common_vert_structs + "#define SKINNING 1\n";
		const std::string use_preprocessor_defines_frag = preprocessor_defines                          + "#define SKINNING 1\n";
		outline_prog_with_skinning = new OpenGLProgram(
			"outline_prog_with_skinning",
			new OpenGLShader(use_shader_dir + "/outline_vert_shader.glsl", version_directive, use_preprocessor_defines_vert, GL_VERTEX_SHADER),
			new OpenGLShader(use_shader_dir + "/outline_frag_shader.glsl", version_directive, use_preprocessor_defines_frag, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(outline_prog_with_skinning);
		getUniformLocations(outline_prog_with_skinning); // Make sure any unused uniforms have their locations set to -1.

		bindPerObjectVertDataToProgram(outline_prog_with_skinning);

		if(!binding_point_layout_qualifier_support)
		{
			bindUniformBlockToProgram(outline_prog_with_skinning, "SharedVertUniforms",		SHARED_VERT_UBO_BINDING_POINT_INDEX);
			bindUniformBlockToProgram(outline_prog_with_skinning, "JointMatrixUniforms",	JOINT_MATRICES_UBO_BINDING_POINT_INDEX);
		}

		outline_prog_with_skinning->uses_skinning = true;
		outline_prog_with_skinning->uses_vert_uniform_buf_obs = true;
	}

	//------------------------------------------- Build edge extract prog -------------------------------------------
	edge_extract_prog = new OpenGLProgram(
		"edge_extract",
		new OpenGLShader(use_shader_dir + "/edge_extract_vert_shader.glsl", version_directive, preprocessor_defines, GL_VERTEX_SHADER),
		new OpenGLShader(use_shader_dir + "/edge_extract_frag_shader.glsl", version_directive, preprocessor_defines, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(edge_extract_prog);
	getUniformLocations(edge_extract_prog); // Make sure any unused uniforms have their locations set to -1.
	edge_extract_tex_location			= edge_extract_prog->getUniformLocation("tex");
	edge_extract_col_location			= edge_extract_prog->getUniformLocation("col");
	edge_extract_line_width_location	= edge_extract_prog->getUniformLocation("line_width");

	//------------------------------------------- Build compute-SSAO prog -------------------------------------------
	if(settings.ssao)
	{
		compute_ssao_prog = buildComputeSSAOProg();
		blur_ssao_prog = buildBlurSSAOProg();
		ssr_blur_pyramid->build(*this, MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		prepass_resolve_prog = buildPrepassResolveProg();
	}

	//------------------------------------------- Build irradiance probe progs -------------------------------------------
	if(irradianceProbesEnabled())
	{
		probe_bake_from_cubemap_prog = buildProbeBakeFromCubeMapProg();
		probe_capture_env_prog = buildProbeCaptureEnvProgram();
		probe_convolve_prog = buildProbeConvolveProg();
		probe_debug_prog = buildProbeDebugProg();

		clearProbeIrradianceAtlas(); // Also sets global_sky_probe_needs_bake.
	}


	if(settings.render_to_offscreen_renderbuffers)
	{
		buildDownsizeAndBlurPrograms();
		
		//------------------------------------------- Build final_imaging_prog -------------------------------------------
		final_imaging_prog = buildFinalImagingProg();
		
		//------------------------------------------- Build OIT_composite_prog -------------------------------------------
		{
			const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_OIT_composite, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc.
			OIT_composite_prog = new OpenGLProgram(
				"OIT_composite",
				new OpenGLShader(use_shader_dir + "/OIT_composite_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
				new OpenGLShader(use_shader_dir + "/OIT_composite_frag_shader.glsl", version_directive, key_defs + preprocessor_defines + frag_utils_glsl, GL_FRAGMENT_SHADER),
				getAndIncrNextProgramIndex(),
				/*wait for build to complete=*/true
			);
			addProgram(OIT_composite_prog);

			OIT_composite_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Sampler2D, "transparent_accum_texture");
			assert(OIT_composite_prog->user_uniform_info.back().index == OIT_COMPOSITE_TRANSPARENT_ACCUM_TEX_UNIFORM_INDEX);
			if(use_order_indep_transparency)
				assert(OIT_composite_prog->user_uniform_info.back().loc >= 0);

			OIT_composite_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Sampler2D, "total_transmittance_texture");
			assert(OIT_composite_prog->user_uniform_info.back().index == OIT_COMPOSITE_TOTAL_TRANSMITTANCE_TEX_UNIFORM_INDEX);
			if(use_order_indep_transparency)
				assert(OIT_composite_prog->user_uniform_info.back().loc >= 0);
		}

		//------------------------------------------- Build dof_blur_prog -------------------------------------------
		{
			const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_dof_blur, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc.
			dof_blur_prog = new OpenGLProgram(
				"dof_blur",
				new OpenGLShader(use_shader_dir + "/dof_blur_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
				new OpenGLShader(use_shader_dir + "/dof_blur_frag_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_frag_structs, GL_FRAGMENT_SHADER),
				getAndIncrNextProgramIndex(),
				/*wait for build to complete=*/true
			);
			addProgram(dof_blur_prog);

			dof_blur_depth_tex_location = dof_blur_prog->getUniformLocation("depth_tex");
			assert(dof_blur_depth_tex_location >= 0);
			dof_blur_strength_location = dof_blur_prog->getUniformLocation("dof_blur_strength");
			assert(dof_blur_strength_location >= 0);
			dof_blur_focus_distance_location = dof_blur_prog->getUniformLocation("focus_distance");
			assert(dof_blur_focus_distance_location >= 0);

			if(!binding_point_layout_qualifier_support)
				bindUniformBlockToProgram(dof_blur_prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		}

		buildFogPostProcessProg();

		if(settings.volumetric_clouds_support)
			buildVolumetricCloudProgs();
	}

	//------------------------------------------- Build scatter prog for updating data on GPU -------------------------------------------
	if(use_scatter_shader)
	{
		data_updates_ssbo = new SSBO();
		data_updates_ssbo->allocate(sizeof(DataUpdateStruct) * 64 * 1024, /*map memory=*/false);


		OpenGLShaderRef scatter_data_compute_shader = new OpenGLShader(use_shader_dir + "/scatter_data_compute_shader.glsl", version_directive, preprocessor_defines_with_common_vert_structs, GL_COMPUTE_SHADER);
		scatter_data_prog = new OpenGLProgram("scatter data", scatter_data_compute_shader, NULL, getAndIncrNextProgramIndex(), /*wait for build to complete=*/true);

		glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/DATA_UPDATES_SSBO_BINDING_POINT_INDEX, this->data_updates_ssbo->handle);

		if(!binding_point_layout_qualifier_support)
		{
			bindShaderStorageBlockToProgram(scatter_data_prog, "DataUpdate", DATA_UPDATES_SSBO_BINDING_POINT_INDEX);
			bindShaderStorageBlockToProgram(scatter_data_prog, "PerObjectVertUniforms", PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX);
		}
	}

	//------------------------------------------- Build draw_aurora_tex_prog -------------------------------------------
	draw_aurora_tex_prog = buildAuroraProgram();

	OpenGLProgram::useNoPrograms();
}


// The per-object vert data SSBO is full.  Expand it.
void OpenGLEngine::expandPerObVertDataBuffer()
{
	const size_t cur_num_items = per_ob_vert_data_buffer->byteSize() / sizeof(PerObjectVertUniforms);
	const size_t new_num_items = cur_num_items * 2;
	
	SSBORef old_buf = per_ob_vert_data_buffer;
	per_ob_vert_data_buffer = new SSBO();
	per_ob_vert_data_buffer->allocate(sizeof(PerObjectVertUniforms) * new_num_items, /*map_memory=*/false);

	// conPrint("Expanded per_ob_vert_data_buffer size to: " + toString(new_num_items) + " items (" + toString(per_ob_vert_data_buffer->byteSize()) + " B)");

	// Do an on-GPU (hopefully) copy of the old buffer to the new buffer.
	glBindBuffer(GL_COPY_READ_BUFFER, old_buf->handle);
	glBindBuffer(GL_COPY_WRITE_BUFFER, per_ob_vert_data_buffer->handle);
	glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, /*readOffset=*/0, /*writeOffset=*/0, old_buf->byteSize());

	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX, this->per_ob_vert_data_buffer->handle); // Bind new buffer to binding point

	for(size_t i=cur_num_items; i<new_num_items; ++i)
		per_ob_vert_data_free_indices.insert((int)i);
}


// The material data SSBO is full.  Expand it.
void OpenGLEngine::expandPhongBuffer()
{
	const size_t cur_num_items = phong_buffer->byteSize() / sizeof(PhongUniforms);
	const size_t new_num_items = cur_num_items * 2;
	
	SSBORef old_buf = phong_buffer;
	phong_buffer = new SSBO();
	phong_buffer->allocate(sizeof(PhongUniforms) * new_num_items, /*map_memory=*/false);

	// conPrint("Expanded phong_buffer size to: " + toString(new_num_items) + " items (" + toString(phong_buffer->byteSize()) + " B)");

	// Do an on-GPU copy of the old buffer to the new buffer.
	glBindBuffer(GL_COPY_READ_BUFFER, old_buf->handle);
	glBindBuffer(GL_COPY_WRITE_BUFFER, phong_buffer->handle);
	glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, /*readOffset=*/0, /*writeOffset=*/0, old_buf->byteSize());

	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/PHONG_DATA_SSBO_BINDING_POINT_INDEX, this->phong_buffer->handle); // Bind new buffer to binding point

	for(size_t i=cur_num_items; i<new_num_items; ++i)
		phong_buffer_free_indices.insert((int)i);
}


// The joint matrices SSBO is full.  Expand it.
void OpenGLEngine::expandJointMatricesBuffer(size_t min_extra_needed)
{
	const size_t cur_num_items = joint_matrices_ssbo->byteSize() / sizeof(Matrix4f);
	const size_t new_num_items = myMax<size_t>(Maths::roundToNextHighestPowerOf2(cur_num_items + min_extra_needed), cur_num_items * 2);

	SSBORef old_buf = joint_matrices_ssbo;
	joint_matrices_ssbo = new SSBO();
	joint_matrices_ssbo->allocate(sizeof(Matrix4f) * new_num_items, /*map_memory=*/false);

	// conPrint("Expanded joint_matrices_ssbo size to: " + toString(new_num_items) + " items (" + toString(joint_matrices_ssbo->byteSize()) + " B)");

	// Do an on-GPU copy of the old buffer to the new buffer.
	glBindBuffer(GL_COPY_READ_BUFFER, old_buf->handle);
	glBindBuffer(GL_COPY_WRITE_BUFFER, joint_matrices_ssbo->handle);
	glCopyBufferSubData(GL_COPY_READ_BUFFER, GL_COPY_WRITE_BUFFER, /*readOffset=*/0, /*writeOffset=*/0, old_buf->byteSize());

	glBindBufferBase(GL_SHADER_STORAGE_BUFFER, /*binding point=*/JOINT_MATRICES_SSBO_BINDING_POINT_INDEX, this->joint_matrices_ssbo->handle); // Bind new buffer to binding point

	joint_matrices_allocator->expand(new_num_items);
}


static const bool PRINT_PROG_BUILD_TIMES = false;


// Called when a program that has been asynchronously compiling+linking has finished.
void OpenGLEngine::finishBuildingProg(OpenGLProgram* prog)
{
	ZoneScoped; // Tracy profiler
	// conPrint("================== Async building OpenGL program '" + prog->prog_name + "' took " + doubleToStringNDecimalPlaces(Clock::getCurTimeRealSec() - prog->build_start_time, 4) + " s ==================");

	prog->forceFinishLinkAndDoPostLinkCode();

	if(prog->prog_name == "phong")
		doPostBuildForPhongProgram(prog);
	else if(prog->prog_name == "transparent")
		doPostBuildForTransparentProgram(prog);
	else if(prog->prog_name == "depth")
		doPostBuildForDepthDrawProgram(prog);
	else if(prog->prog_name == "particle_draw")
		doPostBuildForParticleDrawProgram(prog);
	else
	{
		// User-defined custom program
		if(prog->uses_vert_uniform_buf_obs)
			bindCommonVertUniformBlocksToProgram(prog);
	}


	// Iterate over all objects, if they are using this program, update their program flags, in particular PROGRAM_FINISHED_BUILDING_BITFLAG
	for(auto si = scenes.begin(); si != scenes.end(); ++si)
	{
		const OpenGLScene* scene = si->ptr();

		const GLObjectRef* const scene_obs = scene->objects.vector.data();
		const size_t scene_obs_size        = scene->objects.vector.size();
		for(size_t i=0; i<scene_obs_size; ++i)
		{
			// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
			if(i + 16 < scene_obs_size)
				_mm_prefetch((const char*)(&scene_obs[i + 16]->materials), _MM_HINT_T0);

			GLObject* const ob = scene_obs[i].ptr();
			bool need_ob_rebuild = false;

			const size_t ob_materials_size           = ob->materials.size();
			const OpenGLMaterial* const ob_materials = ob->materials.data();
			for(uint32 z = 0; z < ob_materials_size; ++z)
				if(ob_materials[z].shader_prog.ptr() == prog || ob_materials[z].depth_draw_shader_prog.ptr() == prog)
				{
					need_ob_rebuild = true;
					break;
				}

			if(need_ob_rebuild)
			{
				rebuildObjectDepthDrawBatches(*ob);
				rebuildDenormalisedDrawData(*ob);
			}
		}
	}
}


OpenGLProgramRef OpenGLEngine::buildEnvProgram()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_env, ProgramKeyArgs()));

	OpenGLProgramRef new_env_prog = new OpenGLProgram(
		"env",
		new OpenGLShader(shaders_dir + "/env_vert_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_vert_structs, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/env_frag_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_frag_structs, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(new_env_prog);
	new_env_prog->uses_phong_uniforms = true;
	new_env_prog->uses_vert_uniform_buf_obs = true;

	getUniformLocations(new_env_prog);
	setStandardTextureUnitUniformsForProgram(*new_env_prog);
	bindCommonVertUniformBlocksToProgram(new_env_prog);

	checkUniformBlockSize(new_env_prog, "PhongUniforms", sizeof(PhongUniforms));

	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(new_env_prog, "PhongUniforms",				PHONG_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(new_env_prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
	}

	return new_env_prog;
}


void OpenGLEngine::buildDownsizeAndBlurPrograms()
{
	//------------------------------------------- Build downsize prog -------------------------------------------
	{
		const std::string use_preprocessor_defines = preprocessor_defines + "#define DOWNSIZE_FROM_MAIN_BUF 0\n";
		downsize_prog = new OpenGLProgram(
			"downsize",
			new OpenGLShader(shaders_dir + "/downsize_vert_shader.glsl", version_directive, use_preprocessor_defines  , GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/downsize_frag_shader.glsl", version_directive, use_preprocessor_defines, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(downsize_prog);
		downsize_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Int, "dest_xres");
		downsize_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Int, "dest_yres");
	}
			
	//------------------------------------------- Build downsize_from_main_buf_prog -------------------------------------------
	{
		const std::string use_preprocessor_defines = preprocessor_defines + "#define DOWNSIZE_FROM_MAIN_BUF 1\n";
		downsize_from_main_buf_prog = new OpenGLProgram(
			"downsize_from_main_buf",
			new OpenGLShader(shaders_dir + "/downsize_vert_shader.glsl", version_directive, use_preprocessor_defines, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/downsize_frag_shader.glsl", version_directive, use_preprocessor_defines, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(downsize_from_main_buf_prog);
		downsize_from_main_buf_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Int, "dest_xres");
		downsize_from_main_buf_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Int, "dest_yres");

		//if(use_order_indep_transparency)
		//{
		//	downsize_from_main_buf_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Sampler2D, "transparent_accum_texture");
		//	assert(downsize_from_main_buf_prog->user_uniform_info.back().index == DOWNSIZE_TRANSPARENT_ACCUM_TEX_UNIFORM_INDEX);
		//	assert(downsize_from_main_buf_prog->user_uniform_info.back().loc >= 0);
		//
		//	downsize_from_main_buf_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Sampler2D, "total_transmittance_texture");
		//	assert(downsize_from_main_buf_prog->user_uniform_info.back().index == DOWNSIZE_TOTAL_TRANSMITTANCE_TEX_UNIFORM_INDEX);
		//	assert(downsize_from_main_buf_prog->user_uniform_info.back().loc >= 0);
		//}
	}

	//------------------------------------------- Build gaussian_blur_prog -------------------------------------------
	gaussian_blur_prog = new OpenGLProgram(
		"gaussian_blur",
		new OpenGLShader(shaders_dir + "/gaussian_blur_vert_shader.glsl", version_directive, preprocessor_defines, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/gaussian_blur_frag_shader.glsl", version_directive, preprocessor_defines, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(gaussian_blur_prog);
	gaussian_blur_prog->appendUserUniformInfo(UserUniformInfo::UniformType_Int, "x_blur");
}


void OpenGLEngine::buildFogPostProcessProg()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_fog_post, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc.
	fog_post_prog = new OpenGLProgram(
		"fog_post",
		new OpenGLShader(shaders_dir + "/dof_blur_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/fog_frag_shader.glsl",      version_directive, key_defs + preprocessor_defines_with_common_frag_structs, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(fog_post_prog);

	getUniformLocations(fog_post_prog);
	setStandardTextureUnitUniformsForProgram(*fog_post_prog);

	fog_post_depth_tex_loc = fog_post_prog->getUniformLocation("depth_tex");   assert(fog_post_depth_tex_loc >= 0);

	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(fog_post_prog, "MaterialCommonUniforms", MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(fog_post_prog, "FogSettings",	           FOG_SETTINGS_UBO_BINDING_POINT_INDEX);
	}
}


void OpenGLEngine::buildVolumetricCloudProgs()
{
	{
		const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_cloud, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc.
		cloud_prog = new OpenGLProgram(
			"cloud",
			new OpenGLShader(shaders_dir + "/dof_blur_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/cloud_frag_shader.glsl",    version_directive, key_defs + preprocessor_defines_with_common_frag_structs + cloud_march_glsl, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(cloud_prog);

		getUniformLocations(cloud_prog);
		setStandardTextureUnitUniformsForProgram(*cloud_prog);

		cloud_depth_tex_loc  = cloud_prog->getUniformLocation("depth_tex");         assert(cloud_depth_tex_loc  >= 0);
		cloud_shape_tex_loc  = cloud_prog->getUniformLocation("cloud_shape_tex");   assert(cloud_shape_tex_loc  >= 0);
		cloud_detail_tex_loc = cloud_prog->getUniformLocation("cloud_detail_tex");  assert(cloud_detail_tex_loc >= 0);

		checkUniformBlockSize(cloud_prog, "CloudSettings", sizeof(CloudGPUSettings));

		if(!binding_point_layout_qualifier_support)
		{
			bindUniformBlockToProgram(cloud_prog, "MaterialCommonUniforms", MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
			bindUniformBlockToProgram(cloud_prog, "CloudSettings",          CLOUD_SETTINGS_UBO_BINDING_POINT_INDEX);
		}
	}

	{
		// Same shader, with the ray set up per direction rather than per screen pixel.
		const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_cloud_env, ProgramKeyArgs())) + "#define CLOUD_ENV_MAP 1\n";
		cloud_env_prog = new OpenGLProgram(
			"cloud_env",
			new OpenGLShader(shaders_dir + "/dof_blur_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/cloud_frag_shader.glsl",    version_directive, key_defs + preprocessor_defines_with_common_frag_structs + cloud_march_glsl, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(cloud_env_prog);

		getUniformLocations(cloud_env_prog);
		setStandardTextureUnitUniformsForProgram(*cloud_env_prog);

		cloud_env_depth_tex_loc  = cloud_env_prog->getUniformLocation("depth_tex");
		cloud_env_debug_pattern_loc = cloud_env_prog->getUniformLocation("cloud_env_debug_pattern");  assert(cloud_env_debug_pattern_loc >= 0);
		cloud_env_shape_tex_loc  = cloud_env_prog->getUniformLocation("cloud_shape_tex");   assert(cloud_env_shape_tex_loc  >= 0);
		cloud_env_detail_tex_loc = cloud_env_prog->getUniformLocation("cloud_detail_tex");  assert(cloud_env_detail_tex_loc >= 0);

		if(!binding_point_layout_qualifier_support)
		{
			bindUniformBlockToProgram(cloud_env_prog, "MaterialCommonUniforms", MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
			bindUniformBlockToProgram(cloud_env_prog, "CloudSettings",          CLOUD_SETTINGS_UBO_BINDING_POINT_INDEX);
		}
	}

	{
		const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_cloud_composite, ProgramKeyArgs()));
		cloud_composite_prog = new OpenGLProgram(
			"cloud_composite",
			new OpenGLShader(shaders_dir + "/dof_blur_vert_shader.glsl",         version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/cloud_composite_frag_shader.glsl",  version_directive, key_defs + preprocessor_defines_with_common_frag_structs, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(cloud_composite_prog);

		getUniformLocations(cloud_composite_prog);
		setStandardTextureUnitUniformsForProgram(*cloud_composite_prog);

		cloud_composite_depth_tex_loc = cloud_composite_prog->getUniformLocation("depth_tex");      assert(cloud_composite_depth_tex_loc >= 0);
		cloud_composite_cloud_tex_loc = cloud_composite_prog->getUniformLocation("cloud_texture");  assert(cloud_composite_cloud_tex_loc >= 0);

		if(!binding_point_layout_qualifier_support)
			bindUniformBlockToProgram(cloud_composite_prog, "MaterialCommonUniforms", MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
	}
}


OpenGLProgramRef OpenGLEngine::buildAuroraProgram()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_draw_aurora_tex, ProgramKeyArgs()));

	OpenGLProgramRef prog = new OpenGLProgram(
		"draw_aurora_tex",
		new OpenGLShader(shaders_dir + "/draw_aurora_tex_vert_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_vert_structs, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/draw_aurora_tex_frag_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_frag_structs, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(prog);

	getUniformLocations(prog);
	setStandardTextureUnitUniformsForProgram(*prog);

	checkUniformBlockSize(prog, "MaterialCommonUniforms",	sizeof(MaterialCommonUniforms));

	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(prog, "SharedVertUniforms",			SHARED_VERT_UBO_BINDING_POINT_INDEX);
	}

	return prog;
}


OpenGLProgramRef OpenGLEngine::buildProbeBakeFromCubeMapProg()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_blur_ssao, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc. for frag_utils_glsl.

	OpenGLProgramRef prog = new OpenGLProgram(
		"probe_bake_from_cubemap",
		new OpenGLShader(shaders_dir + "/blur_ssao_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER), // Plain unit-quad-to-clip-space vertex shader.
		new OpenGLShader(shaders_dir + "/probe_bake_from_cubemap_frag_shader.glsl", version_directive, key_defs + preprocessor_defines + frag_utils_glsl, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	getUniformLocations(prog); // Make sure any unused uniforms have their locations set to -1.
	addProgram(prog);

	probe_bake_source_cube_tex_location = prog->getUniformLocation("source_cube_tex");
	probe_bake_tile_origin_location     = prog->getUniformLocation("probe_tile_origin");
	probe_bake_env_phi_location         = prog->getUniformLocation("env_phi");

	return prog;
}


OpenGLProgramRef OpenGLEngine::buildComputeSSAOProg()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_compute_ssao, ProgramKeyArgs()));

	OpenGLProgramRef prog = new OpenGLProgram(
		"compute_ssao",
		new OpenGLShader(shaders_dir + "/compute_ssao_vert_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_vert_structs, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/compute_ssao_frag_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_frag_structs, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(prog);
	getUniformLocations(prog); // Make sure any unused uniforms have their locations set to -1.
	setStandardTextureUnitUniformsForProgram(*prog);

	compute_ssao_normal_tex_location = prog->getUniformLocation("normal_tex");
	compute_ssao_depth_tex_location = prog->getUniformLocation("depth_tex");
	compute_ssao_num_steps_location = prog->getUniformLocation("num_steps");

	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(prog, "SharedVertUniforms",			SHARED_VERT_UBO_BINDING_POINT_INDEX);
	}

	return prog;
}


OpenGLProgramRef OpenGLEngine::buildBlurSSAOProg()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_blur_ssao, ProgramKeyArgs()));

	OpenGLProgramRef prog = new OpenGLProgram(
		"blur_ssao",
		new OpenGLShader(shaders_dir + "/blur_ssao_vert_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_vert_structs, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/blur_ssao_frag_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_frag_structs, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	getUniformLocations(prog);
	addProgram(prog);
	setStandardTextureUnitUniformsForProgram(*prog);

	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(prog, "SharedVertUniforms",			SHARED_VERT_UBO_BINDING_POINT_INDEX);
	}

	blur_ssao_depth_normal_tex_location = prog->getUniformLocation("depth_normal_tex");

	assert(prog->user_uniform_info.size() == 0);
	prog->appendUserUniformInfo(UserUniformInfo::UniformType_Int, "blur_x");

	return prog;
}


OpenGLProgramRef OpenGLEngine::buildPrepassResolveProg()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_blur_ssao, ProgramKeyArgs()));

	OpenGLProgramRef prog = new OpenGLProgram(
		"prepass_resolve",
		new OpenGLShader(shaders_dir + "/blur_ssao_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER), // Plain unit-quad-to-clip-space vertex shader.
		new OpenGLShader(shaders_dir + "/prepass_resolve_frag_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	getUniformLocations(prog); // Make sure any unused uniforms have their locations set to -1.
	addProgram(prog);

	prepass_resolve_colour_tex_location  = prog->getUniformLocation("colour_tex");
	prepass_resolve_normal_tex_location  = prog->getUniformLocation("normal_tex");
	prepass_resolve_depth_tex_location   = prog->getUniformLocation("depth_tex");
	prepass_resolve_num_samples_location = prog->getUniformLocation("num_samples");

	return prog;
}


OpenGLProgramRef OpenGLEngine::buildFinalImagingProg()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_final_imaging, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc.
	OpenGLProgramRef prog = new OpenGLProgram(
		"final_imaging",
		new OpenGLShader(shaders_dir + "/final_imaging_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/final_imaging_frag_shader.glsl", version_directive, key_defs + preprocessor_defines + frag_utils_glsl, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(prog);
	prog->appendUserUniformInfo(UserUniformInfo::UniformType_Float, "bloom_strength");
	assert(prog->user_uniform_info.back().index == FINAL_IMAGING_BLOOM_STRENGTH_UNIFORM_INDEX);
	assert(prog->user_uniform_info.back().loc >= 0);

	prog->appendUserUniformInfo(UserUniformInfo::UniformType_Float, "exposure_factor");
	assert(prog->user_uniform_info.back().index == FINAL_IMAGING_EXPOSURE_FACTOR_UNIFORM_INDEX);
	assert(prog->user_uniform_info.back().loc >= 0);

	prog->appendUserUniformInfo(UserUniformInfo::UniformType_Float, "saturation_multiplier");
	assert(prog->user_uniform_info.back().index == FINAL_IMAGING_SATURATION_MULTIPLIER_UNIFORM_INDEX);
	assert(prog->user_uniform_info.back().loc >= 0);

	// Note that even if use_order_indep_transparency is false, we still need to create these user uniforms, because FINAL_IMAGING_BLUR_TEX_UNIFORM_START is hard-coded and refers to user uniforms past these.
	//prog->appendUserUniformInfo(UserUniformInfo::UniformType_Sampler2D, "transparent_accum_texture");
	//assert(prog->user_uniform_info.back().index == FINAL_IMAGING_TRANSPARENT_ACCUM_TEX_UNIFORM_INDEX);
	//if(use_order_indep_transparency)
	//	assert(prog->user_uniform_info.back().loc >= 0);
	//
	//prog->appendUserUniformInfo(UserUniformInfo::UniformType_Sampler2D, "total_transmittance_texture");
	//assert(prog->user_uniform_info.back().index == FINAL_IMAGING_TOTAL_TRANSMITTANCE_TEX_UNIFORM_INDEX);
	//if(use_order_indep_transparency)
	//	assert(prog->user_uniform_info.back().loc >= 0);

	for(int i=0; i<NUM_BLUR_DOWNSIZES; ++i)
	{
		prog->appendUserUniformInfo(UserUniformInfo::UniformType_Sampler2D, "blur_tex_" + toString(i));
		assert(prog->user_uniform_info.back().index == FINAL_IMAGING_BLUR_TEX_UNIFORM_START + i);
	}

	return prog;
}


OpenGLProgramRef OpenGLEngine::getPhongProgram(const ProgramKey& key) // Throws glare::Exception on shader compilation failure.
{
	ZoneScoped; // Tracy profiler

	if(progs[key] == NULL)
	{
		Timer timer;

		const std::string key_defs = preprocessorDefsForKey(key);
		const std::string use_vert_defs = key_defs + preprocessor_defines_with_common_vert_structs;
		const std::string use_frag_defs = key_defs + preprocessor_defines_with_common_frag_structs;

		OpenGLProgramRef phong_prog = new OpenGLProgram(
			"phong",
			new OpenGLShader(shaders_dir + "/phong_vert_shader.glsl", version_directive, use_vert_defs, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/phong_frag_shader.glsl", version_directive, use_frag_defs, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/!parallel_shader_compile_support
		);
		addProgram(phong_prog);
		phong_prog->key = key;
		phong_prog->uses_phong_uniforms = true;
		phong_prog->uses_vert_uniform_buf_obs = true;
		phong_prog->supports_gpu_resident = true;
		phong_prog->uses_skinning = key.skinning;

		progs[key] = phong_prog;

		if(!parallel_shader_compile_support)
		{
			phong_prog->forceFinishLinkAndDoPostLinkCode();
			doPostBuildForPhongProgram(phong_prog);
		}

		if(PRINT_PROG_BUILD_TIMES) conPrint("Built phong program.  Elapsed: " + timer.elapsedStringMSWIthNSigFigs(3) + ", key " + key.description());
	}

	return progs[key];
}


void OpenGLEngine::doPostBuildForPhongProgram(OpenGLProgramRef phong_prog)
{
	ZoneScoped; // Tracy profiler

	getUniformLocations(phong_prog);
	setStandardTextureUnitUniformsForProgram(*phong_prog);

	if(!use_ob_and_mat_data_gpu_resident)
	{
		// Check we got the size of our uniform blocks on the CPU side correct.
		// printFieldOffsets(phong_prog, "PhongUniforms");
		checkUniformBlockSize(phong_prog, "PhongUniforms",				sizeof(PhongUniforms));

		bindPerObjectVertDataToProgram(phong_prog);

		if(!binding_point_layout_qualifier_support)
		{
			bindUniformBlockToProgram(phong_prog, "PhongUniforms",			PHONG_UBO_BINDING_POINT_INDEX);
	
			if(phong_prog->uses_skinning)
				bindUniformBlockToProgram(phong_prog, "JointMatrixUniforms",	JOINT_MATRICES_UBO_BINDING_POINT_INDEX);
		}
	}
	else
	{
		// Bind multi-draw-indirect SSBOs to program
		if(!binding_point_layout_qualifier_support)
		{
			bindShaderStorageBlockToProgram(phong_prog, "PerObjectVertUniforms",	PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX);
			bindShaderStorageBlockToProgram(phong_prog, "JointMatricesStorage",		JOINT_MATRICES_SSBO_BINDING_POINT_INDEX);
			bindShaderStorageBlockToProgram(phong_prog, "PhongUniforms",			PHONG_DATA_SSBO_BINDING_POINT_INDEX);
			if(use_multi_draw_indirect)
				bindShaderStorageBlockToProgram(phong_prog, "ObAndMatIndicesStorage",	OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX);
			else
				bindUniformBlockToProgram(phong_prog, "ObJointAndMatIndices",		OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX);
		}
	}

	checkUniformBlockSize(phong_prog, "MaterialCommonUniforms",	sizeof(MaterialCommonUniforms));
	checkUniformBlockSize(phong_prog, "SharedVertUniforms",		sizeof(SharedVertUniforms));

	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(phong_prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(phong_prog, "SharedVertUniforms",			SHARED_VERT_UBO_BINDING_POINT_INDEX);
	}
		
	if(light_buffer.nonNull())
	{
		if(!binding_point_layout_qualifier_support)
			bindShaderStorageBlockToProgram(phong_prog, "LightDataStorage", LIGHT_DATA_SSBO_BINDING_POINT_INDEX);
	}
	else
		// Bind "LightDataStorage" uniform block in the shader to the binding point with index LIGHT_DATA_UBO_BINDING_POINT_INDEX.
		bindUniformBlockToProgram(phong_prog, "LightDataStorage",		LIGHT_DATA_UBO_BINDING_POINT_INDEX);
}


OpenGLProgramRef OpenGLEngine::getTransparentProgram(const ProgramKey& key) // Throws glare::Exception on shader compilation failure.
{
	ZoneScoped; // Tracy profiler
	// TODO: use buildProgram() below

	if(progs[key] == NULL)
	{
		Timer timer;

		const std::string key_defs = preprocessorDefsForKey(key);
		const std::string use_vert_defs = key_defs + preprocessor_defines_with_common_vert_structs;
		const std::string use_frag_defs = key_defs + preprocessor_defines_with_common_frag_structs;

		OpenGLProgramRef prog = new OpenGLProgram(
			"transparent",
			new OpenGLShader(shaders_dir + "/transparent_vert_shader.glsl", version_directive, use_vert_defs, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/transparent_frag_shader.glsl", version_directive, use_frag_defs, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/!parallel_shader_compile_support
		);
		addProgram(prog);
		prog->key = key;
		prog->uses_phong_uniforms = true;
		prog->uses_vert_uniform_buf_obs = true;
		prog->supports_gpu_resident = true;
		prog->uses_skinning = key.skinning;

		progs[key] = prog;

		if(!parallel_shader_compile_support)
		{
			prog->forceFinishLinkAndDoPostLinkCode();
			doPostBuildForTransparentProgram(prog);
		}

		if(PRINT_PROG_BUILD_TIMES) conPrint("Built transparent program.  Elapsed: " + timer.elapsedStringMSWIthNSigFigs(3) + ", key " + key.description());
	}

	return progs[key];
}


void OpenGLEngine::doPostBuildForTransparentProgram(OpenGLProgramRef prog)
{
	ZoneScoped; // Tracy profiler

	getUniformLocations(prog);
	setStandardTextureUnitUniformsForProgram(*prog);

	// Check we got the size of our uniform blocks on the CPU side correct.
	if(!use_ob_and_mat_data_gpu_resident)
	{
		checkUniformBlockSize(prog, "PhongUniforms",				sizeof(PhongUniforms));

		bindPerObjectVertDataToProgram(prog);

		if(!binding_point_layout_qualifier_support)
		{
			bindUniformBlockToProgram(prog, "PhongUniforms",			PHONG_UBO_BINDING_POINT_INDEX);
		
			if(prog->uses_skinning)
				bindUniformBlockToProgram(prog, "JointMatrixUniforms",	JOINT_MATRICES_UBO_BINDING_POINT_INDEX);
		}
	}
	else
	{
		if(!binding_point_layout_qualifier_support)
		{
			bindShaderStorageBlockToProgram(prog, "PerObjectVertUniforms",	PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX);
			bindShaderStorageBlockToProgram(prog, "JointMatricesStorage",	JOINT_MATRICES_SSBO_BINDING_POINT_INDEX);
			bindShaderStorageBlockToProgram(prog, "PhongUniforms",			PHONG_DATA_SSBO_BINDING_POINT_INDEX);
			if(use_multi_draw_indirect)
				bindShaderStorageBlockToProgram(prog, "ObAndMatIndicesStorage",	OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX);
			else
				bindUniformBlockToProgram(prog, "ObJointAndMatIndices",		OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX);
		}
	}

	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(prog, "SharedVertUniforms",			SHARED_VERT_UBO_BINDING_POINT_INDEX);
	}

	if(light_buffer.nonNull())
	{
		if(!binding_point_layout_qualifier_support)
			bindShaderStorageBlockToProgram(prog, "LightDataStorage",	LIGHT_DATA_SSBO_BINDING_POINT_INDEX);
	}
	else
		bindUniformBlockToProgram(prog, "LightDataStorage",			LIGHT_DATA_UBO_BINDING_POINT_INDEX);
}


void OpenGLEngine::addProgram(OpenGLProgramRef prog)
{
	if(prog->program_index >= prog_vector.size())
		prog_vector.resize(prog->program_index + 1);

	prog_vector[prog->program_index] = prog;

	if(!prog->built_successfully)
	{
		assert(!ContainerUtils::contains(building_progs, prog.ptr()));
		building_progs.push_back(prog.ptr());
	}
}


// shader_name_prefix should be something like "water" or "participating_media"
OpenGLProgramRef OpenGLEngine::buildProgram(const string_view shader_name_prefix, const ProgramKey& key) // Throws glare::Exception on shader compilation failure.
{
	ZoneScoped; // Tracy profiler

	if(progs[key] == NULL)
	{
		Timer timer;

		const std::string key_defs = preprocessorDefsForKey(key);
		std::string use_vert_defs = key_defs + preprocessor_defines_with_common_vert_structs;
		std::string use_frag_defs = key_defs + preprocessor_defines_with_common_frag_structs;

		if(shader_name_prefix == "water")
		{
			// The water vertex and fragment shaders each sum part of the wave spectrum - the vertex shader displaces
			// the tessellated mesh by the components it is fine enough to carry, the fragment shader adds the finer
			// ones to the shading normal - so they share a single definition of that spectrum.
			const std::string water_wave_utils_glsl = FileUtils::readEntireFileTextMode(shaders_dir + "/water_wave_utils.glsl");
			use_vert_defs += water_wave_utils_glsl;
			use_frag_defs += water_wave_utils_glsl;

			use_frag_defs += cloud_march_glsl; // Water marches the clouds itself.  Empty unless volumetric clouds are supported.
		}

		OpenGLProgramRef prog = new OpenGLProgram(
			toString(shader_name_prefix),
			new OpenGLShader(shaders_dir + "/" + toString(shader_name_prefix) + "_vert_shader.glsl", version_directive, use_vert_defs, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/" + toString(shader_name_prefix) + "_frag_shader.glsl", version_directive, use_frag_defs, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(prog);
		prog->key = key;
		prog->uses_phong_uniforms = true;
		prog->uses_vert_uniform_buf_obs = true;
		prog->supports_gpu_resident = true;

		progs[key] = prog;

		getUniformLocations(prog);
		setStandardTextureUnitUniformsForProgram(*prog);

		// water_frag_shader.glsl only references CloudSettings when its WATER_RAYMARCH_CLOUDS define is on, so
		// the block may have been optimised away.
		if((shader_name_prefix == "water") && settings.volumetric_clouds_support &&
			(glGetUniformBlockIndex(prog->program, "CloudSettings") != GL_INVALID_INDEX))
		{
			checkUniformBlockSize(prog, "CloudSettings", sizeof(CloudGPUSettings));
			if(!binding_point_layout_qualifier_support)
				bindUniformBlockToProgram(prog, "CloudSettings", CLOUD_SETTINGS_UBO_BINDING_POINT_INDEX);
		}

		// Check we got the size of our uniform blocks on the CPU side correct.
		if(!use_ob_and_mat_data_gpu_resident)
		{
			checkUniformBlockSize(prog, "PhongUniforms",				sizeof(PhongUniforms));

			if(!binding_point_layout_qualifier_support)
				bindUniformBlockToProgram(prog, "PhongUniforms",			PHONG_UBO_BINDING_POINT_INDEX);
			bindPerObjectVertDataToProgram(prog);
		}
		else
		{
			if(!binding_point_layout_qualifier_support)
			{
				bindShaderStorageBlockToProgram(prog, "PerObjectVertUniforms",	PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX);
				//bindShaderStorageBlockToProgram(prog, "JointMatricesStorage",	JOINT_MATRICES_SSBO_BINDING_POINT_INDEX);
				bindShaderStorageBlockToProgram(prog, "PhongUniforms",			PHONG_DATA_SSBO_BINDING_POINT_INDEX);
				if(use_multi_draw_indirect)
					bindShaderStorageBlockToProgram(prog, "ObAndMatIndicesStorage",	OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX);
				else
					bindUniformBlockToProgram(prog, "ObJointAndMatIndices",		OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX);
			}
		}

		if(!binding_point_layout_qualifier_support)
		{
			bindUniformBlockToProgram(prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
			bindUniformBlockToProgram(prog, "SharedVertUniforms",			SHARED_VERT_UBO_BINDING_POINT_INDEX);
		}

		//if(light_buffer.nonNull())
		//	bindShaderStorageBlockToProgram(prog, "LightDataStorage", LIGHT_DATA_SSBO_BINDING_POINT_INDEX);
		//else
		//	bindUniformBlockToProgram(prog, "LightDataStorage",		LIGHT_DATA_UBO_BINDING_POINT_INDEX);

		if(PRINT_PROG_BUILD_TIMES) conPrint("Built '" + toString(shader_name_prefix) + "' program.  Elapsed: " + timer.elapsedStringMSWIthNSigFigs(3) + ", key " + key.description());
	}

	return progs[key];
}


OpenGLProgramRef OpenGLEngine::getImposterProgram(const ProgramKey& key) // Throws glare::Exception on shader compilation failure.
{
	ZoneScoped; // Tracy profiler

	if(progs[key] == NULL)
	{
		Timer timer;

		const std::string key_defs = preprocessorDefsForKey(key);
		const std::string use_vert_defs = key_defs + preprocessor_defines_with_common_vert_structs;
		const std::string use_frag_defs = key_defs + preprocessor_defines_with_common_frag_structs;

		OpenGLProgramRef prog = new OpenGLProgram(
			"imposter",
			new OpenGLShader(shaders_dir + "/imposter_vert_shader.glsl", version_directive, use_vert_defs, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/imposter_frag_shader.glsl", version_directive, use_frag_defs, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/true
		);
		addProgram(prog);
		prog->key = key;
		prog->uses_phong_uniforms = true;
		prog->uses_vert_uniform_buf_obs = true;

		progs[key] = prog;

		getUniformLocations(prog);
		setStandardTextureUnitUniformsForProgram(*prog);

		if(!binding_point_layout_qualifier_support)
		{
			bindUniformBlockToProgram(prog, "PhongUniforms",				PHONG_UBO_BINDING_POINT_INDEX);
			bindUniformBlockToProgram(prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
			bindUniformBlockToProgram(prog, "SharedVertUniforms",			SHARED_VERT_UBO_BINDING_POINT_INDEX);
		}
		bindPerObjectVertDataToProgram(prog);

		if(PRINT_PROG_BUILD_TIMES) conPrint("Built imposter program.  Elapsed: " + timer.elapsedStringMSWIthNSigFigs(3) + ", key " + key.description());
	}

	return progs[key];
}


OpenGLProgramRef OpenGLEngine::getDepthDrawProgram(const ProgramKey& key_) // Throws glare::Exception on shader compilation failure.
{
	ZoneScoped; // Tracy profiler

	// Only some fields are relevant for picking the correct depth draw prog.  Set the other options to false to avoid unnecessary state changes.
	ProgramKey key = key_;
	
	if(!key_.use_wind_vert_shader)
		key.vert_colours = false; // Vert colours will only be used for wind
	key.vert_tangents = false;
	key.lightmapping = false;
	key.gen_planar_uvs = false; // relevant?
	key.draw_planar_uv_grid = false;
	// relevant: key.skinning
	// relevant: use_wind_vert_shader
	key.fancy_double_sided = false; // for now
	key.terrain = false;
//	key.decal = false;
//	key.participating_media = false;
//	key.vert_tangents = false;
	// relevant: sdf_text
//	key.fancy_double_sided = false;
//	key.combined = false;

	key.rebuildKeyVal();


	if(progs[key] == NULL)
	{
		Timer timer;

		const std::string key_defs = preprocessorDefsForKey(key);
		const std::string use_vert_defs = key_defs + preprocessor_defines_with_common_vert_structs;
		const std::string use_frag_defs = key_defs + preprocessor_defines_with_common_frag_structs;

		OpenGLProgramRef prog = new OpenGLProgram(
			"depth",
			new OpenGLShader(shaders_dir + "/depth_vert_shader.glsl", version_directive, use_vert_defs, GL_VERTEX_SHADER),
			new OpenGLShader(shaders_dir + "/depth_frag_shader.glsl", version_directive, use_frag_defs, GL_FRAGMENT_SHADER),
			getAndIncrNextProgramIndex(),
			/*wait for build to complete=*/!parallel_shader_compile_support
		);
		addProgram(prog);
		prog->key = key;
		prog->is_depth_draw = true;
		prog->depth_draw_samples_diffuse_tex  = key.alpha_test || key.sdf_text;
		prog->depth_draw_reads_depth_uniforms = key.alpha_test || key.sdf_text || key.imposter || key.imposterable || key.materialise_effect;
		prog->uses_vert_uniform_buf_obs = true;
		prog->supports_gpu_resident = true;
		prog->uses_skinning = key.skinning;

		progs[key] = prog;

		if(!parallel_shader_compile_support)
		{
			prog->forceFinishLinkAndDoPostLinkCode();
			doPostBuildForDepthDrawProgram(prog);
		}

		if(PRINT_PROG_BUILD_TIMES) conPrint("Built depth-draw program.  Elapsed: " + timer.elapsedStringMSWIthNSigFigs(3) + ", key " + key.description());
	}

	return progs[key];
}


void OpenGLEngine::doPostBuildForDepthDrawProgram(OpenGLProgramRef prog)
{
	ZoneScoped; // Tracy profiler

	getUniformLocations(prog);
	setStandardTextureUnitUniformsForProgram(*prog);
	
	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(prog, "MaterialCommonUniforms",		MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(prog, "SharedVertUniforms",			SHARED_VERT_UBO_BINDING_POINT_INDEX);
	}

	if(!use_ob_and_mat_data_gpu_resident)
	{
		checkUniformBlockSize(prog, "DepthUniforms",				sizeof(DepthUniforms)); // Check we got the size of our uniform blocks on the CPU side correct.

		bindPerObjectVertDataToProgram(prog);

		if(!binding_point_layout_qualifier_support)
		{
			bindUniformBlockToProgram(prog, "DepthUniforms",			DEPTH_UNIFORM_UBO_BINDING_POINT_INDEX);

			if(prog->uses_skinning)
				bindUniformBlockToProgram(prog, "JointMatrixUniforms",	JOINT_MATRICES_UBO_BINDING_POINT_INDEX);
		}
	}
	else
	{
		if(!binding_point_layout_qualifier_support)
		{
			bindShaderStorageBlockToProgram(prog, "PerObjectVertUniforms",	PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX);
			bindShaderStorageBlockToProgram(prog, "JointMatricesStorage",	JOINT_MATRICES_SSBO_BINDING_POINT_INDEX);
			bindShaderStorageBlockToProgram(prog, "PhongUniforms",			PHONG_DATA_SSBO_BINDING_POINT_INDEX);
			if(use_multi_draw_indirect)
				bindShaderStorageBlockToProgram(prog, "ObAndMatIndicesStorage",	OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX);
			else
				bindUniformBlockToProgram(prog, "ObJointAndMatIndices",		OB_JOINT_AND_MAT_INDICES_UBO_BINDING_POINT_INDEX);
		}
	}
}


OpenGLProgramRef OpenGLEngine::getProgramWithFallbackOnError(const ProgramKey& key) // On shader compilation failure, just returns a default phong program.
{
	try
	{
		switch(key.program_name)
		{
			case ProgramKey::ProgramName_phong:
				return getPhongProgram(key);
			case ProgramKey::ProgramName_transparent:
				return getTransparentProgram(key);
			case ProgramKey::ProgramName_imposter:
				return getImposterProgram(key);
			case ProgramKey::ProgramName_water:
				return buildProgram("water", key);
			case ProgramKey::ProgramName_participatingMedia:
				return buildProgram("participating_media", key);
			case ProgramKey::ProgramName_depth:
				return getDepthDrawProgram(key);
			default:
			{
				assert(0);
				throw glare::Exception("getProgramWithFallbackOnError(): unhandled program name " + toString(key.program_name) + ".");
			}
		}
	}
	catch(glare::Exception& e)
	{
		conPrint("ERROR: " + e.what());
		return this->fallback_phong_prog;
	}
}


OpenGLProgramRef OpenGLEngine::getDepthDrawProgramWithFallbackOnError(const ProgramKey& key) // On shader compilation failure, just returns a default phong program.
{
	try
	{
		return getDepthDrawProgram(key);
	}
	catch(glare::Exception& e)
	{
		conPrint("ERROR: " + e.what());
		return this->fallback_depth_prog;
	}
}



// We want the outline textures to have the same resolution as the viewport.
void OpenGLScene::buildOutlineTextures(OpenGLEngine* engine)
{
	const size_t outline_tex_w = myMax(16, viewport_w);
	const size_t outline_tex_h = myMax(16, viewport_h);

	 // conPrint("buildOutlineTextures(), size: " + toString(outline_tex_w) + " x " + toString(outline_tex_h));

	js::Vector<uint8, 16> buf(outline_tex_w * outline_tex_h * 4, 0); // large enough for RGBA below

	outline_solid_tex = new OpenGLTexture(outline_tex_w, outline_tex_h, engine,
		buf,
		OpenGLTextureFormat::Format_RGB_Linear_Uint8,
		OpenGLTexture::Filtering_Bilinear,
		OpenGLTexture::Wrapping_Clamp // Clamp texture reads otherwise edge outlines will wrap around to other side of frame.
	);

	outline_edge_tex = new OpenGLTexture(outline_tex_w, outline_tex_h, engine,
		buf,
		OpenGLTextureFormat::Format_RGBA_Linear_Uint8,
		OpenGLTexture::Filtering_Bilinear
	);

	outline_solid_framebuffer = new FrameBuffer();
	outline_edge_framebuffer  = new FrameBuffer();

	outline_solid_framebuffer->attachTexture(*outline_solid_tex, GL_COLOR_ATTACHMENT0);
	outline_edge_framebuffer->attachTexture(*outline_edge_tex, GL_COLOR_ATTACHMENT0);

	//if(false)
	//{
	//	current_scene->overlay_objects.clear();
	//
	//	// TEMP: Add overlay quad to preview texture
	//	Reference<OverlayObject> preview_overlay_ob = new OverlayObject();
	//	preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-1.0, 0, -0.999f);
	//	preview_overlay_ob->material.shader_prog = this->overlay_prog;
	//	preview_overlay_ob->material.albedo_texture = outline_solid_tex;
	//	preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
	//	addOverlayObject(preview_overlay_ob);
	//
	//	preview_overlay_ob = new OverlayObject();
	//	preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0.0,0,-0.999f);
	//	preview_overlay_ob->material.shader_prog = this->overlay_prog;
	//	preview_overlay_ob->material.albedo_texture = outline_edge_tex;
	//	preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
	//	addOverlayObject(preview_overlay_ob);
	//}
}


void OpenGLScene::createSSAOTextures(OpenGLEngine* engine, bool normal_texture_is_uint)
{
	const int xres = myMax(16, viewport_w);
	const int yres = myMax(16, viewport_h);

	const int prepass_xres = xres / 2;
	const int prepass_yres = yres / 2;
	// Prepass textures will use MSAA samples=1


	conPrint("Allocating SSAO buffers and textures with width " + toString(prepass_xres) + " and height " + toString(prepass_yres));


	// We will store roughness in colour w.
	const OpenGLTextureFormat prepass_col_buffer_format = OpenGLTextureFormat::Format_RGBA_Linear_Half;

	const OpenGLTextureFormat normal_buffer_format = normal_texture_is_uint ? OpenGLTextureFormat::Format_RGBA_Integer_Uint8 : OpenGLTextureFormat::Format_RGBA_Linear_Uint8;
	const OpenGLTextureFormat depth_format = OpenGLTextureFormat::Format_Depth_Float;

	prepass_framebuffer = new FrameBuffer();
	
	prepass_colour_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), prepass_col_buffer_format, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	prepass_colour_texture->setDebugName("prepass_colour_texture");
	prepass_normal_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), normal_buffer_format, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	prepass_normal_texture->setDebugName("prepass_normal_texture");
	prepass_depth_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), depth_format, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	prepass_depth_texture->setDebugName("prepass_depth_texture");

	prepass_framebuffer->attachTextures(*prepass_colour_texture, GL_COLOR_ATTACHMENT0,
	                                    *prepass_normal_texture, GL_COLOR_ATTACHMENT1,
	                                    *prepass_depth_texture,  GL_DEPTH_ATTACHMENT);
	prepass_framebuffer->bindForDrawing();
	prepass_framebuffer->setTwoDrawBuffers(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1); // Draw to colour and normal buffer
	prepass_framebuffer->unbindFromDrawing();

	// The multisampled pre-pass textures, resolved to the textures above.  See OpenGLEngine::drawColourAndDepthPrePass().
	const int PREPASS_MSAA_SAMPLES = 4;
	prepass_msaa_framebuffer = new FrameBuffer();
	prepass_msaa_colour_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), prepass_col_buffer_format, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/PREPASS_MSAA_SAMPLES);
	prepass_msaa_colour_texture->setDebugName("prepass_msaa_colour_texture");
	prepass_msaa_normal_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), normal_buffer_format, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/PREPASS_MSAA_SAMPLES);
	prepass_msaa_normal_texture->setDebugName("prepass_msaa_normal_texture");
	prepass_msaa_depth_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), depth_format, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/PREPASS_MSAA_SAMPLES);
	prepass_msaa_depth_texture->setDebugName("prepass_msaa_depth_texture");

	prepass_msaa_framebuffer->attachTextures(*prepass_msaa_colour_texture, GL_COLOR_ATTACHMENT0,
	                                         *prepass_msaa_normal_texture, GL_COLOR_ATTACHMENT1,
	                                         *prepass_msaa_depth_texture,  GL_DEPTH_ATTACHMENT);
	prepass_msaa_framebuffer->bindForDrawing();
	prepass_msaa_framebuffer->setTwoDrawBuffers(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1); // Draw to colour and normal buffer
	prepass_msaa_framebuffer->unbindFromDrawing();



	ssao_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), 
		OpenGLTextureFormat::Format_RGBA_Linear_Half/*col_buffer_format*/, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	ssao_texture->setDebugName("ssao_texture");

	blurred_ssao_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), 
		OpenGLTextureFormat::Format_RGBA_Linear_Half, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	blurred_ssao_texture->setDebugName("blurred_ssao_texture");

	blurred_ssao_texture_x = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(), 
		OpenGLTextureFormat::Format_RGBA_Linear_Half, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	blurred_ssao_texture_x->setDebugName("blurred_ssao_texture_x");

	// rgb = SSR hit colour, w = width in texels of the reflected lobe for a hit (see reflectionLobeWidth() in compute_ssao_frag_shader.glsl), or -1 for a miss.
	ssao_specular_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(),
		OpenGLTextureFormat::Format_RGBA_Linear_Half/*col_buffer_format*/, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	ssao_specular_texture->setDebugName("ssao_specular_texture");

	// w is hit coverage.
	blurred_ssao_specular_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(),
		OpenGLTextureFormat::Format_RGBA_Linear_Half, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	blurred_ssao_specular_texture->setDebugName("blurred_ssao_specular_texture");

	ssao_depth_normal_texture = new OpenGLTexture(prepass_xres, prepass_yres, engine, /*data=*/ArrayRef<uint8>(),
		OpenGLTextureFormat::Format_RGBA_Linear_Half, OpenGLTexture::Filtering_Nearest, OpenGLTexture::Wrapping_Clamp, /*has_mipmaps=*/false, /*MSAA_samples=*/1);
	ssao_depth_normal_texture->setDebugName("ssao_depth_normal_texture");

	compute_ssao_framebuffer = new FrameBuffer();
	compute_ssao_framebuffer->attachTextures(*ssao_texture, GL_COLOR_ATTACHMENT0,
	                                         *ssao_specular_texture, GL_COLOR_ATTACHMENT1,
	                                         *ssao_depth_normal_texture, GL_COLOR_ATTACHMENT2);

	blurred_ssao_framebuffer = new FrameBuffer();
	blurred_ssao_framebuffer->attachTexture(*blurred_ssao_texture, GL_COLOR_ATTACHMENT0);

	blurred_ssao_specular_framebuffer = new FrameBuffer();
	blurred_ssao_specular_framebuffer->attachTexture(*blurred_ssao_specular_texture, GL_COLOR_ATTACHMENT0);

	blurred_ssao_framebuffer_x = new FrameBuffer();
	blurred_ssao_framebuffer_x->attachTexture(*blurred_ssao_texture_x, GL_COLOR_ATTACHMENT0);

	ssr_blur_pyramid_textures.set(new SSRBlurPyramidTextures(engine, prepass_xres, prepass_yres));
}


void OpenGLEngine::setViewportDims(int viewport_w_, int viewport_h_)
{
	current_scene->viewport_w = viewport_w_;
	current_scene->viewport_h = viewport_h_;
}


void OpenGLScene::unloadAllData()
{
	this->objects.clear();
	this->transparent_objects.clear();
	this->decal_objects.clear();
	this->alpha_blended_objects.clear();
	this->alpha_punch_through_objects.clear();
	this->splat_cloud_objects.clear();

	this->env_ob->materials[0] = OpenGLMaterial();
}


GLMemUsage OpenGLScene::getTotalMemUsage() const
{
	GLMemUsage sum;
	
	// Multiple objects can share the same mesh data.
	// To avoid double-counting the mesh data, set processed_in_mem_count flag on it when it has been counted.
	// We could also use a local set while counting, setting a flag should be faster though.

	// Clear flag
	for(auto i = objects.begin(); i != objects.end(); ++i)
		(*i)->mesh_data->processed_in_mem_count = false;

	for(auto i = objects.begin(); i != objects.end(); ++i)
	{
		OpenGLMeshRenderData* mesh_data = (*i)->mesh_data.ptr();
		if(!mesh_data->processed_in_mem_count)
		{
			sum += mesh_data->getTotalMemUsage();
			mesh_data->processed_in_mem_count = true;
		}
	}
	return sum;
}


void OpenGLEngine::unloadAllData()
{
	for(auto i = scenes.begin(); i != scenes.end(); ++i)
		(*i)->unloadAllData();

	this->selected_objects.clear();

	// null out the pointer to the opengl engine so the textures doesn't try and call textureBecameUnused() while we're clearing opengl_textures.
	for(auto it = opengl_textures.begin(); it != opengl_textures.end(); ++it)
	{
		it->second.value->inserted_into_opengl_textures = false;
		it->second.value->m_opengl_engine = NULL;
	}
	opengl_textures.clear();

	tex_CPU_mem_usage = 0;
	tex_GPU_mem_usage = 0;
}


const js::AABBox OpenGLEngine::getAABBWSForObjectWithTransform(GLObject& object, const Matrix4f& to_world)
{
	return object.mesh_data->aabb_os.transformedAABBFast(to_world);
}


struct LightDistComparator
{
	LightDistComparator(const Vec4f& use_ob_pos_) : use_ob_pos(use_ob_pos_) {}

	inline bool operator () (const GLLight* a, const GLLight* b)
	{
		return use_ob_pos.getDist2(a->gpu_data.pos) < use_ob_pos.getDist2(b->gpu_data.pos);
	}

	Vec4f use_ob_pos;
};


// Sets object ob_to_world_normal_matrix, ob_to_world_matrix_determinant and aabb_ws, then updates object data on GPU.
void OpenGLEngine::setObjectTransformData(GLObject& object)
{
	assert(::isFinite(object.ob_to_world_matrix.e[0]));

	const Matrix4f& to_world = object.ob_to_world_matrix;

	if(!object.mesh_data->pos_coords_quantised)
	{
		object.dequantise_scale = Vec4f(1.f);
		object.dequantise_translation = Vec4f(0.f);
	}
	else
	{
		object.dequantise_scale = setWToOne(div(object.mesh_data->aabb_os.span(), Vec4f(65535.f)));
		object.dequantise_translation = maskWToZero(object.mesh_data->aabb_os.min_);
	}

	// We will use sign(det(M)) adj(M)^T for the normal matrix, see
	// 'Transforming normals: adjugate transpose vs inverse transpose' - https://forwardscattering.org/post/62
	to_world.getUpperLeftAdjugateTranspose(/*result=*/object.ob_to_world_normal_matrix);

	const float upper_left_det = to_world.upperLeftDeterminant();
	object.ob_to_world_matrix_determinant = upper_left_det;

	// Apply sign(det(M)) factor
	if(upper_left_det < 0.f)
		object.ob_to_world_normal_matrix.negateInPlace();

	object.aabb_ws = object.mesh_data->aabb_os.transformedAABBFast(to_world);

	assignLightsToObject(object);

	updateObjectDataOnGPU(object);
}


void OpenGLEngine::updateObjectDataOnGPU(GLObject& object)
{
	ZoneScoped; // Tracy profiler

	if(ob_data_gpu_resident)
	{
		PerObjectVertUniforms uniforms;
		uniforms.model_matrix = object.ob_to_world_matrix;
		uniforms.normal_matrix = object.ob_to_world_normal_matrix;
		for(int i=0; i<GLObject::MAX_NUM_LIGHT_INDICES; ++i)
			uniforms.light_indices[i] = object.light_indices[i];
		uniforms.depth_draw_depth_bias = object.depth_draw_depth_bias;
		uniforms.model_matrix_upper_left_det = object.ob_to_world_matrix_determinant;
		uniforms.uv0_scale = object.mesh_data->uv0_scale;
		uniforms.uv1_scale = object.mesh_data->uv1_scale;
		uniforms.dequantise_scale = object.dequantise_scale;
		uniforms.dequantise_translation = object.dequantise_translation;

		assert(object.per_ob_vert_data_index >= 0);
		if(object.per_ob_vert_data_index >= 0)
		{
			// Add update to back of data_updates_buffer, if we are using a scatter shader for updating per_ob_vert_data_buffer.
			if(use_scatter_shader)
			{
				DataUpdateStruct data_update;
				data_update.data = uniforms;
				data_update.write_index = object.per_ob_vert_data_index;

				const size_t write_i = data_updates_buffer.size();
				if(write_i < data_updates_ssbo->byteSize())
				{
					data_updates_buffer.resize(write_i + sizeof(DataUpdateStruct));
					std::memcpy(&data_updates_buffer[write_i], &data_update, sizeof(DataUpdateStruct));
				}
				else
					conPrint("Can't add data update to data_updates_buffer, is full");
			}
			else
			{
				per_ob_vert_data_buffer->updateData(/*dest offset=*/object.per_ob_vert_data_index * sizeof(PerObjectVertUniforms), /*src data=*/&uniforms, /*src size=*/sizeof(PerObjectVertUniforms));
			}
		}
	}
}


void OpenGLEngine::updateObjectLightDataOnGPU(GLObject& object)
{
	if(ob_data_gpu_resident)
	{
		PerObjectVertUniforms uniforms;
		for(int i=0; i<GLObject::MAX_NUM_LIGHT_INDICES; ++i)
			uniforms.light_indices[i] = object.light_indices[i];

		static_assert(offsetof(PerObjectVertUniforms, light_indices) == sizeof(Matrix4f)*2 + sizeof(Vec4f)*2);

		assert(object.per_ob_vert_data_index >= 0);
		if(object.per_ob_vert_data_index >= 0)
		{
			assert(!use_scatter_shader);
			
			per_ob_vert_data_buffer->updateData(/*dest offset=*/object.per_ob_vert_data_index * sizeof(PerObjectVertUniforms) + offsetof(PerObjectVertUniforms, light_indices), /*src data=*/uniforms.light_indices, 
				/*src size=*/sizeof(PerObjectVertUniforms::light_indices));
		}
	}
}


// Updates object ob_to_world_inv_transpose_matrix and aabb_ws etc.
void OpenGLEngine::updateObjectTransformData(GLObject& object)
{
	// If the determinant sign changes, then we need to change back-face culling to front-face culling and vice versa.
	// That is done in rebuildDenormalisedDrawData().
	const bool old_det_positive = object.ob_to_world_matrix_determinant >= 0.f;

	setObjectTransformData(object);

	if((object.ob_to_world_matrix_determinant >= 0.f) != old_det_positive)
	{
		rebuildObjectDepthDrawBatches(object);
		rebuildDenormalisedDrawData(object);
	}
}


void OpenGLEngine::objectTransformDataChanged(GLObject& object)
{
	updateObjectDataOnGPU(object);

	// TODO: call assignLightsToObject as well here.  Investigate perf tho because this is called by evalObjectScript().
}




/*
Computing the AABB of a cone light.
Note that this does not quite capture the curved base of the cone, but should be approximately correct.
                   x 
                  /
                /
              /
            /
          /
        /         op
      /
    /
  /
/  cone angle
------------------|---------------|----> dir
       a
<----------- max_light_dist ----->



cos(cone_angle) = a/h = a/max_light_dist
a = max_light_dist * cos(cone_angle)
*/
static inline js::AABBox computelightAABB(const GLLight& light)
{
	const Matrix4f m = Matrix4f::constructFromVectorStatic(light.gpu_data.dir);
	const Vec4f v1 = m.getColumn(0);
	const Vec4f v2 = m.getColumn(1);

	const float max_light_dist = light.max_light_dist;

	const float a = max_light_dist * light.gpu_data.cone_min_cos_angle;
	const float op = max_light_dist * Maths::sinForCos(light.gpu_data.cone_min_cos_angle);

	js::AABBox aabb(light.gpu_data.pos, light.gpu_data.pos);
	aabb.enlargeToHoldPoint(light.gpu_data.pos + light.gpu_data.dir*a + v1 * op + v2 * op);
	aabb.enlargeToHoldPoint(light.gpu_data.pos + light.gpu_data.dir*a - v1 * op + v2 * op);
	aabb.enlargeToHoldPoint(light.gpu_data.pos + light.gpu_data.dir*a + v1 * op - v2 * op);
	aabb.enlargeToHoldPoint(light.gpu_data.pos + light.gpu_data.dir*a - v1 * op - v2 * op);
	aabb.enlargeToHoldPoint(light.gpu_data.pos + light.gpu_data.dir*max_light_dist);

	return aabb;
}


void OpenGLEngine::assignLightsToObject(GLObject& object)
{
	// Assign lights to object
	const js::AABBox ob_aabb_ws = object.aabb_ws;

	assert(ob_aabb_ws.min_.isFinite() && ob_aabb_ws.max_.isFinite());
	if(!ob_aabb_ws.min_.isFinite() || !ob_aabb_ws.max_.isFinite())
		return;

	const Vec4i min_bucket_i = current_scene->light_grid.bucketIndicesForPoint(ob_aabb_ws.min_);
	const Vec4i max_bucket_i = current_scene->light_grid.bucketIndicesForPoint(ob_aabb_ws.max_);

	const int MAX_LIGHTS = 128; // Max number of lights to consider
	const GLLight* lights[MAX_LIGHTS];

	const int64 x_num_buckets = (int64)max_bucket_i[0] - (int64)min_bucket_i[0] + 1;
	const int64 y_num_buckets = (int64)max_bucket_i[1] - (int64)min_bucket_i[1] + 1;
	const int64 z_num_buckets = (int64)max_bucket_i[2] - (int64)min_bucket_i[2] + 1;
	if(x_num_buckets > 256 || y_num_buckets > 256 || z_num_buckets > 256 || (x_num_buckets * y_num_buckets * z_num_buckets) > 256)
		return;

	int num_lights = 0;
	for(int x=min_bucket_i[0]; x <= max_bucket_i[0]; ++x)
	for(int y=min_bucket_i[1]; y <= max_bucket_i[1]; ++y)
	for(int z=min_bucket_i[2]; z <= max_bucket_i[2]; ++z)
	{
		const auto& bucket = current_scene->light_grid.getBucketForIndices(x, y, z);

		for(auto it = bucket.objects.begin(); it != bucket.objects.end(); ++it)
		{
			const GLLight* light = *it;
			if(light->aabb_ws.intersectsAABB(ob_aabb_ws) && num_lights < MAX_LIGHTS)
				lights[num_lights++] = light;
		}
	}

	// Sort lights based on distance from object centre
	const Vec4f use_ob_pos = ob_aabb_ws.centroid();
	LightDistComparator comparator(use_ob_pos);
	std::sort(lights, lights + num_lights, comparator);

	const GLLight* prev_light = NULL;
	int dest_i = 0;
	for(int i=0; i<num_lights; ++i)
	{
		if(lights[i] != prev_light) // Avoid adding the same light twice.
		{
			object.light_indices[dest_i++] = lights[i]->buffer_index;
			prev_light = lights[i];
			if(dest_i >= GLObject::MAX_NUM_LIGHT_INDICES)
				break;
		}
	}

	// Set remaining light indices to -1 (no light)
	for(int i=dest_i; i<GLObject::MAX_NUM_LIGHT_INDICES; ++i)
		object.light_indices[i] = -1;
}


// This is linear-time on the number of objects in the scene.
// Could make it sub-linear by using an acceleration structure for the objects.
void OpenGLEngine::rebuildObjectLightInfoForNewLight(const GLLight& light)
{
	const js::AABBox light_aabb = light.aabb_ws;

	//Timer timer;
	//int num_obs_updated = 0;
	GLObjectRef* const current_scene_obs = current_scene->objects.vector.data();
	const size_t current_scene_obs_size  = current_scene->objects.vector.size();
	for(size_t q=0; q<current_scene_obs_size; ++q)
	{
		// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
		if(q + 16 < current_scene_obs_size)
			_mm_prefetch((const char*)(&current_scene_obs[q + 16]->aabb_ws), _MM_HINT_T0);
	
		GLObject* ob = current_scene_obs[q].ptr();
		if(light_aabb.intersectsAABB(ob->aabb_ws))
		{
			assignLightsToObject(*ob);

			updateObjectLightDataOnGPU(*ob);

			//num_obs_updated++;
		}
	}
	//conPrint("OpenGLEngine::rebuildObjectLightInfoForNewLight(): Assigning lights for " + toString(current_scene->objects.size()) + " objects with " + toString(num_obs_updated) + " updates took " + timer.elapsedStringMSWIthNSigFigs(3));
}


void OpenGLEngine::assignShaderProgToMaterial(OpenGLMaterial& material, bool use_vert_colours, bool uses_instancing, bool uses_skinning, bool use_vert_tangents, bool position_w_is_oct16_normal)
{
	// If the client code has already set a special non-basic shader program (like a grid shader), don't overwrite it.
	if(!material.auto_assign_shader)
	{
		assert(material.shader_prog.nonNull());
		if(material.shader_prog.nonNull())
			return;
	}

	const bool alpha_test = material.albedo_texture && material.albedo_texture->hasAlpha() && material.allow_alpha_test && !material.decal && !material.alpha_blend;

	const bool uses_lightmapping = this->texture_compression_BC6H_support && material.lightmap_texture.nonNull();

	ProgramKeyArgs key_args;
	key_args.alpha_test = alpha_test;
	key_args.vert_colours = use_vert_colours;
	key_args.vert_tangents = use_vert_tangents;
	key_args.instance_matrices = uses_instancing;
	key_args.lightmapping = uses_lightmapping;
	key_args.gen_planar_uvs = material.gen_planar_uvs;
	key_args.draw_planar_uv_grid = material.draw_planar_uv_grid;
	key_args.skinning = uses_skinning;
	key_args.imposter = material.imposter;
	key_args.imposterable = material.imposterable;
	key_args.use_wind_vert_shader = material.use_wind_vert_shader;
	key_args.fancy_double_sided = material.fancy_double_sided;
	key_args.materialise_effect = material.materialise_effect;
	key_args.terrain = material.terrain;
	key_args.decal = material.decal;
	key_args.participating_media = material.participating_media;
	key_args.sdf_text = material.sdf_text;
	key_args.combined = material.combined;
	key_args.position_w_is_oct16_normal = position_w_is_oct16_normal;

	const ProgramKey key(material.participating_media ? ProgramKey::ProgramName_participatingMedia : (material.water ? ProgramKey::ProgramName_water : 
		(material.imposter ? ProgramKey::ProgramName_imposter: (material.transparent ? ProgramKey::ProgramName_transparent : ProgramKey::ProgramName_phong))), 
		key_args);

	material.shader_prog = getProgramWithFallbackOnError(key);

	if(settings.shadow_mapping)
	{
		if(material.transparent || material.water || material.decal || material.participating_media || !material.cast_shadows) // If this material shouldn't cast shadows:
		{
			material.depth_draw_shader_prog = this->fallback_depth_prog; // Just use the default depth-draw program so we don't crash if we accidentally draw with it.
			material.draw_into_depth_buffer = false;
		}
		else
		{
			// Note that some of the depth_key values are set to false in getDepthDrawProgram() to avoid having too many depth programs.
			const ProgramKey depth_key(ProgramKey::ProgramName_depth, key_args);

			material.depth_draw_shader_prog = getDepthDrawProgramWithFallbackOnError(depth_key);
			material.draw_into_depth_buffer = true;
		}
	}
}


void OpenGLEngine::waitForAllBuildingProgramsToBuild()
{
	//================= Check if any building programs are done. =================
	while(!building_progs.empty())
	{
		for(auto it = building_progs.begin(); it != building_progs.end(); )
		{
			OpenGLProgram* prog = *it;
			if(prog->checkLinkingDone())
			{
				it = building_progs.erase(it);

				try
				{
					finishBuildingProg(prog);
				}
				catch(glare::Exception& e)
				{
					conPrint("Error building program: " + e.what());
				}
			}
			else
				++it;
		}

		if(!building_progs.empty())
			PlatformUtils::Sleep(1);
	}
}


// Binds the program's PerObjectVertUniforms block.  With per-object data on the GPU, and if the shader supports it, this is a shader storage block holding all objects' data,
// indexed with the per_ob_data_index uniform.  Otherwise it's a uniform block holding the data for the object being drawn.
void OpenGLEngine::bindPerObjectVertDataToProgram(OpenGLProgramRef prog)
{
#if !defined(OSX) && !defined(EMSCRIPTEN)
	if(ob_data_gpu_resident)
	{
		if(glGetProgramResourceIndex(prog->program, GL_SHADER_STORAGE_BLOCK, "PerObjectVertUniforms") != GL_INVALID_INDEX)
		{
			if(!binding_point_layout_qualifier_support)
				bindShaderStorageBlockToProgram(prog, "PerObjectVertUniforms", PER_OB_VERT_DATA_SSBO_BINDING_POINT_INDEX);
			// This may be -1, if the shader variant doesn't read per-object data, e.g. imposters with instance matrices.  In which case nothing needs to be set when drawing.
			prog->per_ob_data_index_loc = prog->getUniformLocation("per_ob_data_index");
			return;
		}
		else if(glGetUniformBlockIndex(prog->program, "PerObjectVertUniforms") == GL_INVALID_INDEX)
			return; // The shader declares per-object data as a storage block, but this variant doesn't read it, so it has been optimised out.
	}
#endif
	checkUniformBlockSize(prog, "PerObjectVertUniforms", sizeof(PerObjectVertUniforms)); // Check we got the size of our uniform block on the CPU side correct.
	if(!binding_point_layout_qualifier_support)
		bindUniformBlockToProgram(prog, "PerObjectVertUniforms", PER_OBJECT_VERT_UBO_BINDING_POINT_INDEX);
}


void OpenGLEngine::bindCommonVertUniformBlocksToProgram(const Reference<OpenGLProgram>& prog)
{
	if(!binding_point_layout_qualifier_support)
		bindUniformBlockToProgram(prog, "SharedVertUniforms",		SHARED_VERT_UBO_BINDING_POINT_INDEX);
	bindPerObjectVertDataToProgram(prog);
}


Reference<GLObject> OpenGLEngine::allocateObject()
{
	return new GLObject();

	/*glare::PoolAllocator::AllocResult alloc_res = object_pool_allocator.alloc();

	GLObject* ob_ptr = new (alloc_res.ptr) GLObject(); // construct with placement new
	ob_ptr->allocator = &object_pool_allocator;
	ob_ptr->allocation_index = alloc_res.index;

	return ob_ptr;*/
}


int OpenGLEngine::allocPerObVertDataBufferSpot()
{
	assert(ob_data_gpu_resident);

	if(per_ob_vert_data_free_indices.empty()) // If no free indices remain:
		expandPerObVertDataBuffer();
	assert(!per_ob_vert_data_free_indices.empty());

	auto it = per_ob_vert_data_free_indices.begin();
	if(it == per_ob_vert_data_free_indices.end())
	{
		assert(0); // Out of free spaces, and expansion failed somehow.
		return -1;
	}
	else
	{
		const int free_index = *it;
		per_ob_vert_data_free_indices.erase(it);

		return free_index;
	}
}


static void checkMaterial(const OpenGLMaterial& mat)
{
	if(mat.albedo_texture && mat.albedo_texture->getTextureTarget() != GL_TEXTURE_2D)
	{
		conPrint("ERROR: mat.albedo_texture texture type (target) is not a GL_TEXTURE_2D, target is " + getStringForTextureTarget(mat.albedo_texture->getTextureTarget()) + ", will not render correctly.");
	}
}


// MaterialData flag values
#define HAVE_SHADING_NORMALS_FLAG			1
#define HAVE_TEXTURE_FLAG					2
#define HAVE_METALLIC_ROUGHNESS_TEX_FLAG	4
#define HAVE_EMISSION_TEX_FLAG				8
#define IS_HOLOGRAM_FLAG					16 // e.g. no light scattering, just emission
#define IMPOSTER_TEX_HAS_MULTIPLE_ANGLES	32
#define HAVE_NORMAL_MAP_FLAG				64
#define SIMPLE_DOUBLE_SIDED_FLAG			128
#define SWIZZLE_ALBEDO_TEX_R_TO_RGB_FLAG	256 // If the texture is a single channel texture, we want to make it render as greyscale (as opposed to red), e.g. set tex_col.x,y,z = tex_col.x in the frag shader.
#define CONVERT_ALBEDO_FROM_SRGB_FLAG		512 // convert albedo texture colour from non-linear sRGB to linear sRGB in frag shader


static int computeUniformFlagsForMat(const OpenGLMaterial& opengl_mat, const OpenGLMeshRenderData& mesh_data)
{
	const bool swizzle_albedo_tex_r_to_rgb = opengl_mat.albedo_texture && (opengl_mat.albedo_texture->getInternalFormat() == GL_R8);
	
	return
		(mesh_data.has_shading_normals						? HAVE_SHADING_NORMALS_FLAG			: 0) |
		(opengl_mat.albedo_texture.nonNull()				? HAVE_TEXTURE_FLAG					: 0) |
		(opengl_mat.metallic_roughness_texture.nonNull()	? HAVE_METALLIC_ROUGHNESS_TEX_FLAG	: 0) |
		(opengl_mat.emission_texture.nonNull()				? HAVE_EMISSION_TEX_FLAG			: 0) |
		(opengl_mat.hologram								? IS_HOLOGRAM_FLAG					: 0) |
		(opengl_mat.imposter_tex_has_multiple_angles		? IMPOSTER_TEX_HAS_MULTIPLE_ANGLES	: 0) |
		(opengl_mat.normal_map.nonNull()					? HAVE_NORMAL_MAP_FLAG				: 0) |
		(opengl_mat.simple_double_sided						? SIMPLE_DOUBLE_SIDED_FLAG			: 0) |
		(swizzle_albedo_tex_r_to_rgb						? SWIZZLE_ALBEDO_TEX_R_TO_RGB_FLAG	: 0) |
		(opengl_mat.convert_albedo_from_srgb				? CONVERT_ALBEDO_FROM_SRGB_FLAG		: 0);
}


void OpenGLEngine::buildObjectData(const Reference<GLObject>& object)
{
	assert(object->mesh_data.nonNull());
	assert(!object->mesh_data->vertex_spec.attributes.empty());
	//assert(object->mesh_data->vert_vao.nonNull());

	// Check object material indices are in-bounds, so we don't have to check in inner draw loop.
	const ArrayRef<OpenGLBatch> use_src_batches = object->getUsedBatches();
	for(size_t i=0; i<use_src_batches.size(); ++i)
		if(use_src_batches[i].material_index >= object->materials.size())
			throw glare::Exception("GLObject material_index is out of bounds.");


	// Alloc spot in uniform buffer.  Note that we need to do this before updateObjectTransformData() which uses object->per_ob_vert_data_index.
	if(ob_data_gpu_resident)
		object->per_ob_vert_data_index = allocPerObVertDataBufferSpot();

	object->random_num = rng.nextUInt();

	for(size_t i=0; i<object->materials.size(); ++i)
		checkMaterial(object->materials[i]);

	// Build materials
	for(size_t i=0; i<object->materials.size(); ++i)
	{
		assignShaderProgToMaterial(object->materials[i], object->mesh_data->has_vert_colours, /*uses instancing=*/object->instance_matrix_vbo.nonNull(), object->mesh_data->usesSkinning(), object->mesh_data->has_vert_tangents,
			object->mesh_data->position_w_is_oct16_normal);

		object->materials[i].uniform_flags = computeUniformFlagsForMat(object->materials[i], *object->mesh_data);
	}


	const AnimationData& anim_data = object->mesh_data->animation_data;

	// Upload material data to GPU
	if(use_ob_and_mat_data_gpu_resident)
	{
		for(size_t i=0; i<object->materials.size(); ++i)
		{
			PhongUniforms uniforms;
			setUniformsForPhongProg(object->materials[i], *object->mesh_data, uniforms);

			if(phong_buffer_free_indices.empty())
				expandPhongBuffer();
			assert(!phong_buffer_free_indices.empty());

			// Alloc spot in uniform buffer
			auto it = phong_buffer_free_indices.begin();
			if(it == phong_buffer_free_indices.end())
			{
				// Out of free spaces
				assert(0);
				conPrint("Out of space in phong uniforms buffer");
			}
			else
			{
				const int free_index = *it;
				phong_buffer_free_indices.erase(it);

				object->materials[i].material_data_index = free_index;
				phong_buffer->updateData(/*dest offset=*/free_index * sizeof(PhongUniforms), /*src data=*/&uniforms, /*src size=*/sizeof(PhongUniforms));
			}
		}

		// Alloc spot in joint matrices buffer if needed
		if(!anim_data.animations.empty() || !anim_data.joint_nodes.empty())
		{
			const size_t num_joint_matrices = anim_data.joint_nodes.size();

			glare::BestFitAllocator::BlockInfo* block = joint_matrices_allocator->alloc(num_joint_matrices, /*alignment=*/1);
			if(block == NULL)
			{
				expandJointMatricesBuffer(/*min extra needed=*/num_joint_matrices);
				block = joint_matrices_allocator->alloc(num_joint_matrices, /*alignment=*/1);
			}

			if(block == NULL)
			{
				// failed to alloc
				conPrint("Failed to alloc space in joint matrices buffer");
				assert(0);
			}
			else
			{
				object->joint_matrices_base_index = (int)block->aligned_offset;
				object->joint_matrices_block = block;
			}
		}
	}

	// Compute world space AABB of object etc.
	// setObjectTransformData() needs to go before rebuildObjectDepthDrawBatches etc. since we need to set determinant_positive.
	setObjectTransformData(*object);

	rebuildObjectDepthDrawBatches(*object);
	rebuildDenormalisedDrawData(*object);
}


void OpenGLEngine::addObject(const Reference<GLObject>& object)
{
	assert(object->mesh_data && !object->mesh_data->aabb_os.isEmpty());

	buildObjectData(object);

	// Don't add always_visible objects to objects set, we will draw them a special way.
	if(!object->always_visible)
		current_scene->objects.insert(object);

	bool have_transparent_mat    = false;
	bool have_materialise_effect = false;
	bool have_water_mat = false;
	bool have_partic_media_mat = false;
	bool have_alpha_blend_mat = false;
	bool have_decal_mat = false;
	bool have_splat_cloud_mat = false;
	bool have_alpha_punch_mat = false;
	for(size_t i=0; i<object->materials.size(); ++i)
	{
		const OpenGLMaterial& mat = object->materials[i];
		have_transparent_mat    = have_transparent_mat    || mat.transparent;
		have_materialise_effect = have_materialise_effect || mat.materialise_effect;
		have_water_mat          = have_water_mat          || mat.water;
		have_partic_media_mat   = have_partic_media_mat   || mat.participating_media;
		have_alpha_blend_mat    = have_alpha_blend_mat    || mat.alpha_blend;
		have_decal_mat          = have_decal_mat          || mat.decal;
		have_splat_cloud_mat    = have_splat_cloud_mat    || mat.splat_cloud;
		have_alpha_punch_mat    = have_alpha_punch_mat    || mat.alpha_punch_through;
	}

	if(have_transparent_mat)
		current_scene->transparent_objects.insert(object);

	if(have_materialise_effect)
		current_scene->materialise_objects.insert(object);

	if(have_water_mat)
		current_scene->water_objects.insert(object);

	// Splat clouds also set alpha_blend, so that the opaque, depth pre-pass and shadow paths skip them via
	// MATERIAL_ALPHA_BLEND_BITFLAG, but they are drawn by drawSplatClouds() rather than drawAlphaBlendedObjects(), so
	// they go in exactly one of the two sets.
	if((have_partic_media_mat || have_alpha_blend_mat) && !have_splat_cloud_mat)
		current_scene->alpha_blended_objects.insert(object);

	if(have_splat_cloud_mat)
		current_scene->splat_cloud_objects.insert(object);

	if(object->always_visible)
		current_scene->always_visible_objects.insert(object);

	if(have_decal_mat)
		current_scene->decal_objects.insert(object);

#if ALPHA_PUNCH_THROUGH_SUPPORT
	if(have_alpha_punch_mat)
		current_scene->alpha_punch_through_objects.insert(object);
#else
	assert(!have_alpha_punch_mat);
#endif

	const AnimationData& anim_data = object->mesh_data->animation_data;
	if(!anim_data.animations.empty() || !anim_data.joint_nodes.empty())
		current_scene->animated_objects.insert(object);
}


static inline bool backfaceCullMat(const OpenGLMaterial& mat)
{
	return !mat.simple_double_sided && !mat.fancy_double_sided;
}


static inline uint32 faceCullBits(const GLObject& object, const OpenGLMaterial& mat)
{
	return backfaceCullMat(mat) ? ((object.ob_to_world_matrix_determinant >= 0.f) ? CULL_BACKFACE_BITS : CULL_FRONTFACE_BITS) : 0;
}


void OpenGLEngine::rebuildDenormalisedDrawData(GLObject& object)
{
	// Build misc draw info.
	object.vao_and_vbo_key = makeVAOAndVBOKey(
		object.mesh_data->vao_data_index,
		(uint32)object.mesh_data->vbo_handle.vbo_id,
		(uint32)object.mesh_data->indices_vbo_handle.vbo_id,
		object.mesh_data->index_type_bits
	);

	const ArrayRef<OpenGLBatch> use_src_batches = object.getUsedBatches();
	object.batch_draw_info.resize(use_src_batches.size());

	for(size_t i=0; i<use_src_batches.size(); ++i)
	{
		const OpenGLMaterial& mat = object.materials[use_src_batches[i].material_index];

		const uint32 face_culling_bits = faceCullBits(object, mat);
		const uint32 alpha_punch_through_bits = (ALPHA_PUNCH_THROUGH_SUPPORT && mat.alpha_punch_through) ? MATERIAL_ALPHA_PUNCH_THROUGH_BITFLAG : 0;

		object.batch_draw_info[i].program_index_and_flags = mat.shader_prog->program_index |
			(mat.shader_prog->supports_gpu_resident  ? PROG_SUPPORTS_GPU_RESIDENT_BITFLAG : 0) |
			(mat.transparent                 ? MATERIAL_TRANSPARENT_BITFLAG      : 0) |
			(mat.water                       ? MATERIAL_WATER_BITFLAG            : 0) |
			(mat.decal                       ? MATERIAL_DECAL_BITFLAG            : 0) |
			(mat.participating_media         ? MATERIAL_ALPHA_BLEND_BITFLAG      : 0) |
			(mat.alpha_blend                 ? MATERIAL_ALPHA_BLEND_BITFLAG      : 0) |
			(mat.shader_prog->key.alpha_test ? MATERIAL_ALPHA_TEST_BITFLAG       : 0) |
			alpha_punch_through_bits                                                  |
			(face_culling_bits              << MATERIAL_FACE_CULLING_BIT_INDEX)       |
			(mat.shader_prog->isBuilt()      ? PROGRAM_FINISHED_BUILDING_BITFLAG : 0);

		//assert(mat.material_data_index != -1);
		// With GPU-resident material data and bindless textures, drawing doesn't need the OpenGLMaterial, so store the material data index directly.
		// Without bindless textures, the OpenGLMaterial is needed to bind its textures, so store the index into object.materials.
		if(use_ob_and_mat_data_gpu_resident && use_bindless_textures && mat.shader_prog->supports_gpu_resident)
			object.batch_draw_info[i].material_data_or_mat_index = mat.material_data_index;
		else
			object.batch_draw_info[i].material_data_or_mat_index = use_src_batches[i].material_index;
	
		object.batch_draw_info[i].prim_start_offset_B = use_src_batches[i].prim_start_offset_B;
		object.batch_draw_info[i].num_indices         = use_src_batches[i].num_indices;
	}

#if DO_INDIVIDUAL_VAO_ALLOC
	object.vao = object.vert_vao.nonNull() ? object.vert_vao.ptr() : object.mesh_data->individual_vao.ptr();
#else
	VertexBufferAllocator::VAOData& vao_data = vert_buf_allocator->vao_data[object.mesh_data->vao_data_index];
	object.vao = object.vert_vao.nonNull() ? object.vert_vao.ptr() : vao_data.vao.ptr();
#endif
	object.vert_vbo  = object.mesh_data->vbo_handle.vbo.ptr();
	object.index_vbo = object.mesh_data->indices_vbo_handle.index_vbo.ptr();
	object.index_type_and_log2_size = (uint32)object.mesh_data->getIndexType() | (indexTypeLog2SizeBytes(object.mesh_data->getIndexType()) << 16);
	object.instance_matrix_vbo_name = object.instance_matrix_vbo.nonNull() ? object.instance_matrix_vbo->bufferName() : 0;
	object.indices_vbo_handle_offset = (uint32)object.mesh_data->indices_vbo_handle.offset;
	object.vbo_handle_base_vertex = (uint32)object.mesh_data->vbo_handle.base_vertex;
}


// If the material should draw into depth buffer (is not transparent etc.), and the shader program for it has finished building, return a pointer to the program, otherwise NULL
static inline OpenGLProgram* getBuiltDepthDrawProgForMat(OpenGLMaterial& mat)
{
	if(mat.draw_into_depth_buffer && mat.depth_draw_shader_prog.nonNull() && mat.depth_draw_shader_prog->isBuilt())
		return mat.depth_draw_shader_prog.ptr();
	else
		return NULL;
}


// If the material is drawn during a probe capture, and its shader program has finished building, return the
// program, otherwise NULL.  The set of materials matches the flag test drawNonTransparentMaterialBatches() does.
static inline OpenGLProgram* getBuiltProbeCaptureProgForMat(const OpenGLMaterial& mat)
{
	if(mat.shader_prog.nonNull() && mat.shader_prog->isBuilt() &&
		!mat.transparent && !mat.water && !mat.decal && !mat.alpha_blend && !mat.participating_media)
		return mat.shader_prog.ptr();
	else
		return NULL;
}


// Build the batch list used when rendering probe capture cube faces.
//
// It exists to get face culling switched off.  A probe sitting inside solid geometry has that geometry's front
// faces pointing away from it, so with culling on the geometry is not drawn at all and the probe sees straight
// through the wall.  That is bad twice over: the irradiance tile collects sky, and the depth tile records the
// distance to whatever lies beyond the wall rather than to the wall, which disarms the Chebyshev test in
// sampleProbeGridIrradiance() that exists to stop such a probe leaking into everything around it.
//
// Zeroing the culling bits in the key is enough - setFaceCulling() already reads zero as 'disabled', so the
// existing per-batch state machine does the rest and the draw loops need no special case.
//
// Note that batches are not merged the way rebuildObjectDepthDrawBatches() merges them.  There, two contiguous
// batches sharing a program can be collapsed because the depth-draw shaders that allow it read no material
// textures.  These are the full material shaders, so two batches with the same program still sample different
// textures, and merging them would draw one material's geometry with another's textures.  Merging becomes
// worthwhile once there is a stripped capture-specific permutation to build this list against.
void OpenGLEngine::rebuildObjectProbeCaptureBatches(GLObject& object)
{
	const ArrayRef<OpenGLBatch> use_src_batches = object.getUsedBatches();

	// Count first: materials that a capture does not draw get no batch at all, so this is not just the source
	// batch count.
	size_t num_batches_required = 0;
	for(size_t i=0; i<use_src_batches.size(); ++i)
		if(getBuiltProbeCaptureProgForMat(object.materials[use_src_batches[i].material_index]))
			num_batches_required++;

	object.probe_capture_batches.resize(num_batches_required);

	size_t dest_batch_i = 0;
	for(size_t i=0; i<use_src_batches.size(); ++i)
	{
		const uint32 mat_index = use_src_batches[i].material_index;
		const OpenGLMaterial& mat = object.materials[mat_index];

		const OpenGLProgram* prog = getBuiltProbeCaptureProgForMat(mat);
		if(prog == NULL)
			continue;

		GLObjectBatchDrawInfo& info = object.probe_capture_batches[dest_batch_i++];

		// Face culling bits deliberately left zero.  The material category bits (transparent, water, decal,
		// alpha blend) are left out as well: everything that reaches this list is drawn, so there is nothing
		// left for the draw loop to test them for.
		info.program_index_and_flags = prog->program_index |
			(prog->supports_gpu_resident ? PROG_SUPPORTS_GPU_RESIDENT_BITFLAG : 0) |
			PROGRAM_FINISHED_BUILDING_BITFLAG;

		assert((mat.material_data_index != -1) || !use_ob_and_mat_data_gpu_resident);
		if(use_ob_and_mat_data_gpu_resident && use_bindless_textures && prog->supports_gpu_resident) // See comment in rebuildDenormalisedDrawData()
			info.material_data_or_mat_index = mat.material_data_index;
		else
			info.material_data_or_mat_index = mat_index;

		info.prim_start_offset_B = use_src_batches[i].prim_start_offset_B;
		info.num_indices         = use_src_batches[i].num_indices;
	}
	assert(dest_batch_i == num_batches_required);
}


void OpenGLEngine::rebuildObjectDepthDrawBatches(GLObject& object)
{
	// Compute shadow mapping depth-draw batches.  We can merge multiple index batches into one if they are contiguous, if they share the same depth-draw shader, and the depth-draw shader does not do alpha testing.
	// Not doing alpha testing is important because there might be different textures assigned to different materials that use the same shader program, and we need to use the correct texture.
	// This greatly reduces the number of batches (and hence draw calls) in many cases.
	if(settings.shadow_mapping)
	{
		const uint32 index_type_size_B = indexTypeSizeBytes(object.mesh_data->getIndexType());
		const ArrayRef<OpenGLBatch> use_src_batches = object.getUsedBatches();

		// Do a pass to get number of batches required
		OpenGLProgram* prev_depth_prog = NULL;
		uint32 prev_face_cull = CULL_BACKFACE_BITS;
		size_t num_batches_required = 0;
		uint32 next_contiguous_offset = 0;
		for(size_t i=0; i<use_src_batches.size(); ++i)
		{
			const uint32 mat_index = use_src_batches[i].material_index;
			OpenGLProgram* cur_depth_prog = getBuiltDepthDrawProgForMat(object.materials[mat_index]);
			const uint32 cur_face_cull = faceCullBits(object, object.materials[mat_index]);
			if((cur_depth_prog != prev_depth_prog) || // If batch depth-draw prog differs:
				(cur_face_cull != prev_face_cull) || // or face culling differs:
				(cur_depth_prog && cur_depth_prog->depth_draw_samples_diffuse_tex) || // Or if the programs both do alpha testing:
				(use_src_batches[i].prim_start_offset_B != next_contiguous_offset)) // Or this batch's primitives are not immediately after the previous batch's primitives:
			{
				if(prev_depth_prog) // Will be NULL for transparent materials and when i = 0.  We don't need a batch for transparent materials.
					num_batches_required++;
				prev_depth_prog = cur_depth_prog;
				prev_face_cull = cur_face_cull;
			}
			next_contiguous_offset = use_src_batches[i].prim_start_offset_B + use_src_batches[i].num_indices * index_type_size_B;
		}
		// Finish last batch
		if(prev_depth_prog)
			num_batches_required++;

		object.depth_draw_batches.resize(num_batches_required);

		size_t dest_batch_i = 0;
		prev_depth_prog = NULL;
		prev_face_cull = CULL_BACKFACE_BITS;
		next_contiguous_offset = 0;
		OpenGLBatch current_batch;
		current_batch.material_index = 0;
		current_batch.prim_start_offset_B = 0;
		current_batch.num_indices = 0;
		for(size_t i=0; i<use_src_batches.size(); ++i)
		{
			const uint32 mat_index = use_src_batches[i].material_index;
			OpenGLProgram* cur_depth_prog = getBuiltDepthDrawProgForMat(object.materials[mat_index]);
			const uint32 cur_face_cull = faceCullBits(object, object.materials[mat_index]);
			if((cur_depth_prog != prev_depth_prog) || // If batch depth-draw prog differs:
				(cur_face_cull != prev_face_cull) || // or face culling differs:
				(cur_depth_prog && cur_depth_prog->depth_draw_samples_diffuse_tex) || // Or if the programs both do alpha testing:
				(use_src_batches[i].prim_start_offset_B != next_contiguous_offset)) // Or this batch's primitives are not immediately after the previous batch's primitives:
			{
				// The depth-draw material changed.  So finish the batch.
				if(prev_depth_prog) // Will be NULL for transparent materials and when i = 0.
				{
					object.depth_draw_batches[dest_batch_i].program_index_and_flags = prev_depth_prog->program_index |
						(prev_depth_prog->supports_gpu_resident ? PROG_SUPPORTS_GPU_RESIDENT_BITFLAG : 0) |
						(prev_face_cull                        << MATERIAL_FACE_CULLING_BIT_INDEX)        |
						(prev_depth_prog->isBuilt()             ? PROGRAM_FINISHED_BUILDING_BITFLAG  : 0);

					assert((object.materials[current_batch.material_index].material_data_index != -1) || !use_ob_and_mat_data_gpu_resident);
					if(use_ob_and_mat_data_gpu_resident && use_bindless_textures && prev_depth_prog->supports_gpu_resident) // See comment in rebuildDenormalisedDrawData()
						object.depth_draw_batches[dest_batch_i].material_data_or_mat_index = object.materials[current_batch.material_index].material_data_index;
					else
						object.depth_draw_batches[dest_batch_i].material_data_or_mat_index = current_batch.material_index;

					object.depth_draw_batches[dest_batch_i].prim_start_offset_B        = current_batch.prim_start_offset_B;
					object.depth_draw_batches[dest_batch_i].num_indices                = current_batch.num_indices;

					dest_batch_i++;
				}

				// Start new batch
				current_batch.material_index = mat_index;
				current_batch.prim_start_offset_B = use_src_batches[i].prim_start_offset_B;
				current_batch.num_indices = 0;

				prev_depth_prog = cur_depth_prog;
				prev_face_cull = cur_face_cull;
			}
			next_contiguous_offset = use_src_batches[i].prim_start_offset_B + use_src_batches[i].num_indices * index_type_size_B;

			current_batch.num_indices += use_src_batches[i].num_indices;
		}

		// Finish last batch
		if(prev_depth_prog)
		{
			object.depth_draw_batches[dest_batch_i].program_index_and_flags = prev_depth_prog->program_index |
				(prev_depth_prog->supports_gpu_resident ? PROG_SUPPORTS_GPU_RESIDENT_BITFLAG         : 0) |
				(prev_face_cull                        << MATERIAL_FACE_CULLING_BIT_INDEX)                |
				(prev_depth_prog->isBuilt()             ? PROGRAM_FINISHED_BUILDING_BITFLAG          : 0);

			assert((object.materials[current_batch.material_index].material_data_index != -1) || !use_ob_and_mat_data_gpu_resident);
			if(use_ob_and_mat_data_gpu_resident && use_bindless_textures && prev_depth_prog->supports_gpu_resident) // See comment in rebuildDenormalisedDrawData()
				object.depth_draw_batches[dest_batch_i].material_data_or_mat_index = object.materials[current_batch.material_index].material_data_index;
			else
				object.depth_draw_batches[dest_batch_i].material_data_or_mat_index = current_batch.material_index;
			object.depth_draw_batches[dest_batch_i].prim_start_offset_B = current_batch.prim_start_offset_B;
			object.depth_draw_batches[dest_batch_i].num_indices         = current_batch.num_indices;

			dest_batch_i++;
		}
		assert(dest_batch_i == num_batches_required);


		// Check batches we made.
		for(size_t i=0; i<object.depth_draw_batches.size(); ++i)
		{
			//assert(object.depth_draw_batches[i].material_index < 10000);
			//assert(object.materials[object.depth_draw_batches[i].material_index].depth_draw_shader_prog.nonNull());
		}

		// conPrint("Collapsed " + toString(object.getUsedBatches().size()) + " batches to " + toString(object.depth_draw_batches.size()) + " depth-draw batches");
	}

	// Built here rather than from the five places that call this, so that a new call site cannot forget it and
	// leave captures drawing with stale programs.  Outside the shadow_mapping test above: probe captures do not
	// depend on that setting.
	if(irradianceProbesEnabled())
		rebuildObjectProbeCaptureBatches(object);
}


void OpenGLEngine::updateMaterialDataOnGPU(const GLObject& ob, size_t mat_index)
{
	if(use_ob_and_mat_data_gpu_resident)
	{
		PhongUniforms uniforms;
		setUniformsForPhongProg(ob.materials[mat_index], *ob.mesh_data, uniforms);

		assert(ob.materials[mat_index].material_data_index >= 0);
		if(ob.materials[mat_index].material_data_index >= 0)
		{
			phong_buffer->updateData(/*dest offset=*/ob.materials[mat_index].material_data_index * sizeof(PhongUniforms), /*src data=*/&uniforms, /*src size=*/sizeof(PhongUniforms));
		}
	}
}


#if 0
void OpenGLEngine::addObjectAndLoadTexturesImmediately(const Reference<GLObject>& object)
{
	for(size_t i=0; i<object->materials.size(); ++i)
	{
		if(!object->materials[i].tex_path.empty())
			object->materials[i].albedo_texture = getTexture(object->materials[i].tex_path);
	
		if(!object->materials[i].metallic_roughness_tex_path.empty())
			object->materials[i].metallic_roughness_texture = getTexture(object->materials[i].metallic_roughness_tex_path);

		if(!object->materials[i].normal_map_path.empty())
			object->materials[i].normal_map = getTexture(object->materials[i].normal_map_path);

		if(!object->materials[i].emission_tex_path.empty())
			object->materials[i].emission_texture = getTexture(object->materials[i].emission_tex_path);
	}

	addObject(object);
}
#endif


void OpenGLEngine::addOverlayObject(const Reference<OverlayObject>& object)
{
	assert(object->ob_to_world_matrix.e[14] > -10000.0);
	assert(isFinite(object->ob_to_world_matrix.e[14]));

	// Check object material indices are in-bounds.
	for(size_t i=0; i<object->mesh_data->batches.size(); ++i)
		if(object->mesh_data->batches[i].material_index >= 1)
			throw glare::Exception("GLObject material_index is out of bounds.");

	current_scene->overlay_objects.insert(object);
	object->material.shader_prog = overlay_prog;
}


void OpenGLEngine::removeOverlayObject(const Reference<OverlayObject>& object)
{
	const size_t num_removed = current_scene->overlay_objects.erase(object);
	if(num_removed == 0)
	{
		conPrint("OpenGLEngine::removeOverlayObject(): Warning: no such object in scene, did not remove anything");
		assert(0);
	}
}


void OpenGLEngine::addLight(GLLightRef light)
{
	current_scene->lights.insert(light);

	// Alloc spot in uniform buffer
	int free_index;
	auto it = light_free_indices.begin();
	if(it == light_free_indices.end())
		free_index = -1; // Out of free spaces
	else
	{
		free_index = *it;
		light_free_indices.erase(it);
	}

	if(free_index >= 0)
	{
		if(light_buffer.nonNull())
			light_buffer->updateData(sizeof(LightGPUData) * free_index, &light->gpu_data, sizeof(LightGPUData));
		else
		{
			assert(light_ubo.nonNull());
			light_ubo->updateData(sizeof(LightGPUData) * free_index, &light->gpu_data, sizeof(LightGPUData));
		}
	}
	light->buffer_index = free_index;

	const js::AABBox light_aabb = computelightAABB(*light);
	light->aabb_ws = light_aabb;

	current_scene->light_grid.insert(light.ptr(), light_aabb);

	rebuildObjectLightInfoForNewLight(*light);

	// addDebugAABB(light_aabb, Colour4f(1.f, 0.2f, 0.2f, 0.2f));
}


void OpenGLEngine::removeLight(GLLightRef light)
{
	current_scene->lights.erase(light);

	if(light->buffer_index >= 0)
	{
		light_free_indices.insert(light->buffer_index);
		light->buffer_index = -1;
	}

	current_scene->light_grid.remove(light.ptr(), light->aabb_ws);
}


void OpenGLEngine::lightUpdated(GLLightRef light)
{
	if(light->buffer_index >= 0)
	{
		if(light_buffer.nonNull())
			light_buffer->updateData(sizeof(LightGPUData) * light->buffer_index, &light->gpu_data, sizeof(LightGPUData));
		else
		{
			assert(light_ubo.nonNull());
			light_ubo->updateData(sizeof(LightGPUData) * light->buffer_index, &light->gpu_data, sizeof(LightGPUData));
		}
	}
}


void OpenGLEngine::setLightPos(GLLightRef light, const Vec4f& new_pos)
{
	const js::AABBox old_aabb_ws = light->aabb_ws;
	light->gpu_data.pos = new_pos;
	const js::AABBox new_aabb_ws = computelightAABB(*light);
	light->aabb_ws = new_aabb_ws;

	// See if the object has changed grid cells
	const Vec4i old_min_bucket_i = current_scene->light_grid.bucketIndicesForPoint(old_aabb_ws.min_);
	const Vec4i old_max_bucket_i = current_scene->light_grid.bucketIndicesForPoint(old_aabb_ws.max_);

	const Vec4i new_min_bucket_i = current_scene->light_grid.bucketIndicesForPoint(new_aabb_ws.min_);
	const Vec4i new_max_bucket_i = current_scene->light_grid.bucketIndicesForPoint(new_aabb_ws.max_);

	if(new_min_bucket_i != old_min_bucket_i || new_max_bucket_i != old_max_bucket_i)
	{
		// cells have changed.
		current_scene->light_grid.remove(light.ptr(), old_aabb_ws);
		current_scene->light_grid.insert(light.ptr(), new_aabb_ws);
	}

	if(light->buffer_index >= 0)
	{
		if(light_buffer.nonNull())
			light_buffer->updateData(sizeof(LightGPUData) * light->buffer_index, &light->gpu_data, sizeof(LightGPUData));
		else
		{
			assert(light_ubo.nonNull());
			light_ubo->updateData(sizeof(LightGPUData) * light->buffer_index, &light->gpu_data, sizeof(LightGPUData));
		}
	}
}


void OpenGLEngine::selectObject(const Reference<GLObject>& object)
{
	this->selected_objects.insert(object.getPointer());
}


void OpenGLEngine::setSelectionOutlineColour(const Colour4f& col)
{
	outline_colour = col;
}


void OpenGLEngine::setSelectionOutlineWidth(float line_width_px)
{
	assert(line_width_px >= 0);

	outline_width_px = line_width_px;
}


void OpenGLEngine::deselectObject(const Reference<GLObject>& object)
{
	this->selected_objects.erase(object.getPointer());
}


void OpenGLEngine::deselectAllObjects()
{
	this->selected_objects.clear();
}


void OpenGLEngine::removeObject(const Reference<GLObject>& object)
{
	size_t num_removed = current_scene->objects.erase(object);
	current_scene->transparent_objects.erase(object);
	current_scene->materialise_objects.erase(object);
	num_removed += current_scene->always_visible_objects.erase(object); // Object will either be in objects or always_visible_objects.
	current_scene->animated_objects.erase(object);
	current_scene->water_objects.erase(object);
	current_scene->decal_objects.erase(object);
	current_scene->alpha_blended_objects.erase(object);
#if ALPHA_PUNCH_THROUGH_SUPPORT // Avoid hashmap lookups if punch-through not supported.
	current_scene->alpha_punch_through_objects.erase(object);
#endif
	current_scene->splat_cloud_objects.erase(object);
	selected_objects.erase(object.getPointer());

	if(ob_data_gpu_resident)
	{
		// Deallocate per-ob data: add object data index back to set of free indices.
		if(object->per_ob_vert_data_index >= 0)
		{
			this->per_ob_vert_data_free_indices.insert(object->per_ob_vert_data_index);
			object->per_ob_vert_data_index = -1;
		}
	}

	if(use_ob_and_mat_data_gpu_resident)
	{
		for(size_t i=0; i<object->materials.size(); ++i)
		{
			// Deallocate material data: add material data index back to set of free indices.
			if(object->materials[i].material_data_index >= 0)
				phong_buffer_free_indices.insert(object->materials[i].material_data_index);
			object->materials[i].material_data_index = -1;
		}

		// Deallocate joint matrices
		if(object->joint_matrices_block)
		{
			this->joint_matrices_allocator->free(object->joint_matrices_block);
			object->joint_matrices_block = NULL;
			object->joint_matrices_base_index = -1;
		}
	}

	if(num_removed == 0)
	{
		//conPrint("OpenGLEngine::removeObject(): Warning: no such object in scene, did not remove anything");
		//assert(0);
	}
}


bool OpenGLEngine::isObjectAdded(const Reference<GLObject>& object) const
{
	return 
		current_scene->objects.contains(object) || 
		current_scene->always_visible_objects.contains(object); // Always-visible objects aren't in objects set.
}


void OpenGLEngine::newMaterialUsed(OpenGLMaterial& mat, bool use_vert_colours, bool uses_instancing, bool uses_skinning, bool use_vert_tangents, bool position_w_is_oct16_normal)
{
	assignShaderProgToMaterial(mat,
		use_vert_colours,
		uses_instancing,
		uses_skinning,
		use_vert_tangents,
		position_w_is_oct16_normal
	);
}


void OpenGLEngine::objectMaterialsUpdated(GLObject& object)
{
	// Add this object to transparent_objects list if it has a transparent material and is not already in the list.
	assert(object.materials.size() > 0);

	bool have_transparent_mat = false;
	bool have_materialise_effect = false;
	bool have_alpha_punch_through_mat = false;
	for(size_t i=0; i<object.materials.size(); ++i)
	{
		OpenGLMaterial& mat = object.materials[i];

		assignShaderProgToMaterial(mat, object.mesh_data->has_vert_colours, /*uses instancing=*/object.instance_matrix_vbo.nonNull(), object.mesh_data->usesSkinning(), object.mesh_data->has_vert_tangents,
			object.mesh_data->position_w_is_oct16_normal);
		have_transparent_mat = have_transparent_mat || mat.transparent;
		have_materialise_effect = have_materialise_effect || mat.materialise_effect;
		have_alpha_punch_through_mat = have_alpha_punch_through_mat || mat.alpha_punch_through;

		mat.uniform_flags = computeUniformFlagsForMat(mat, *object.mesh_data);
	}

	if(have_transparent_mat)
		current_scene->transparent_objects.insert(&object);
	else
		current_scene->transparent_objects.erase(&object); // Remove from transparent material list if it is currently in there.

	if(have_materialise_effect)
		current_scene->materialise_objects.insert(&object);
	else
		current_scene->materialise_objects.erase(&object); // Remove from materialise effect object list if it is currently in there.

#if ALPHA_PUNCH_THROUGH_SUPPORT // Avoid hashmap lookups if punch-through not supported.
	if(have_alpha_punch_through_mat)
		current_scene->alpha_punch_through_objects.insert(&object);
	else
		current_scene->alpha_punch_through_objects.erase(&object);
#else
	assert(!have_alpha_punch_through_mat);
#endif


	// Update material data on GPU
	{
		for(size_t i=0; i<object.materials.size(); ++i)
			updateMaterialDataOnGPU(object, i);
	}

	rebuildObjectDepthDrawBatches(object); // Since material alpha may have changed, need to recompute depth-draw batches
	rebuildDenormalisedDrawData(object);
}


void OpenGLEngine::updateAllMaterialDataOnGPU(GLObject& object) // Don't reassign shaders, just upload material data to GPU for each material
{
	for(size_t i=0; i<object.materials.size(); ++i)
		updateMaterialDataOnGPU(object, i);
}


// If a GLObject is inserted in the world, then shader progs will be assigned to the materials.
// Assigned shader progs are required for rebuildDenormalisedDrawData().
static bool areShadersAssigned(const GLObject& ob)
{
	ZoneScoped; // Tracy profiler

	for(size_t i=0; i<ob.materials.size(); ++i)
		if(ob.materials[i].shader_prog.isNull())
			return false;
	return true;
}


void OpenGLEngine::materialTextureChanged(GLObject& ob, OpenGLMaterial& mat)
{
	ZoneScoped; // Tracy profiler

	if(areShadersAssigned(ob))
	{
		mat.uniform_flags = computeUniformFlagsForMat(mat, *ob.mesh_data);

		if(mat.material_data_index >= 0) // Object may have not been inserted into engine yet, so material_data_index might not have been set yet.
		{
			assert(use_ob_and_mat_data_gpu_resident);

			PhongUniforms uniforms;
			setUniformsForPhongProg(mat, *ob.mesh_data, uniforms);

			phong_buffer->updateData(/*dest offset=*/mat.material_data_index * sizeof(PhongUniforms), /*src data=*/&uniforms, /*src size=*/sizeof(PhongUniforms));
		}

		// Since texture may have changed from one with alpha to one without, or vice-versa, we may need to assign a new shader.
		assignShaderProgToMaterial(mat, ob.mesh_data->has_vert_colours, /*uses instancing=*/ob.instance_matrix_vbo.nonNull(), ob.mesh_data->usesSkinning(), ob.mesh_data->has_vert_tangents, ob.mesh_data->position_w_is_oct16_normal);

		rebuildObjectDepthDrawBatches(ob);
		rebuildDenormalisedDrawData(ob);
	}
}


void OpenGLEngine::objectBatchDataChanged(GLObject& object)
{
	rebuildObjectDepthDrawBatches(object);
	rebuildDenormalisedDrawData(object);
}


// Return an OpenGL texture based on tex_path.  Loads it from disk if needed.  Blocking.
// Throws glare::Exception
Reference<OpenGLTexture> OpenGLEngine::getTexture(const std::string& tex_path, const TextureParams& params)
{
	try
	{
		const std::string tex_key = this->texture_server.nonNull() ? this->texture_server->keyForPath(tex_path) : tex_path;

		const OpenGLTextureKey texture_key(tex_key);

		// If the OpenGL texture for this path has already been created, return it.
		auto res = this->opengl_textures.find(texture_key);
		if(res != this->opengl_textures.end())
		{
			// If there was only one reference to the texture, it was the reference from the opengl_textures map, so it was unused.  Mark it as used.
			if(res->second.value->getRefCount() == 1)
				this->textureBecameUsed(res->second.value.ptr());
			return res->second.value;
		}

		
		Reference<Map2D> map;
		if(texture_server.nonNull())
		{
			map = texture_server->getTexForPath(".", tex_path);// TEMP HACK: need to set base dir here
		}
		else
		{
			ImFormatDecoder::ImageDecodingOptions options;
			options.ETC_support = this->texture_compression_ETC_support;

			map = ImFormatDecoder::decodeImage(".", tex_path, options);
		}

		Reference<OpenGLTexture> opengl_tex = this->getOrLoadOpenGLTextureForMap2D(texture_key, *map, params);

		return opengl_tex;
	}
	catch(TextureServerExcep& e)
	{
		throw glare::Exception(e.what());
	}
}


// If the texture identified by key has been loaded into OpenGL, then return the OpenGL texture.
// If the texture is not loaded, return a null reference.
Reference<OpenGLTexture> OpenGLEngine::getTextureIfLoaded(const OpenGLTextureKey& texture_key)
{
	auto res = this->opengl_textures.find(texture_key);
	if(res != this->opengl_textures.end())
	{
		if(res->second.value->getRefCount() == 1)
			this->textureBecameUsed(res->second.value.ptr());
		return res->second.value;
	}
	else
		return Reference<OpenGLTexture>();
}


// Initially based on http://iquilezles.org/www/articles/frustumcorrect/frustumcorrect.htm, but improved.
static inline bool AABBIntersectsFrustum(const Planef* frustum_clip_planes, int num_frustum_clip_planes, const js::AABBox& frustum_aabb, const js::AABBox& aabb_ws)
{
	if(frustum_aabb.disjoint(aabb_ws) != 0) // If the frustum AABB is disjoint from the object AABB:
		return false;
	// Do this test first since we can cull a lot of objects cheaply (about 8 cycles for disjoint()) with this test.


	const Vec4f min_ws = aabb_ws.min_;
	const Vec4f max_ws = aabb_ws.max_;

	// For each frustum plane, check if AABB is completely on front side of plane, if so, then the AABB
	// does not intersect the frustum.
	// We'll do this by checking each vertex of the AABB against the plane (in parallel with SSE).
	for(int z=0; z<num_frustum_clip_planes; ++z) 
	{
#ifndef NDEBUG
		float refdist;
		{
			const Vec4f normal = frustum_clip_planes[z].getNormal();
			float dist = std::numeric_limits<float>::infinity();
			dist = myMin(dist, dot(normal, Vec4f(min_ws[0], min_ws[1], min_ws[2], 1.f)));
			dist = myMin(dist, dot(normal, Vec4f(min_ws[0], min_ws[1], max_ws[2], 1.f)));
			dist = myMin(dist, dot(normal, Vec4f(min_ws[0], max_ws[1], min_ws[2], 1.f)));
			dist = myMin(dist, dot(normal, Vec4f(min_ws[0], max_ws[1], max_ws[2], 1.f)));
			dist = myMin(dist, dot(normal, Vec4f(max_ws[0], min_ws[1], min_ws[2], 1.f)));
			dist = myMin(dist, dot(normal, Vec4f(max_ws[0], min_ws[1], max_ws[2], 1.f)));
			dist = myMin(dist, dot(normal, Vec4f(max_ws[0], max_ws[1], min_ws[2], 1.f)));
			dist = myMin(dist, dot(normal, Vec4f(max_ws[0], max_ws[1], max_ws[2], 1.f)));
			//if(dist >= frustum_clip_planes[z].getD())
			//	return false;
			refdist = dist;
		}
	//	const float refD = frustum_clip_planes[z].getD();
#endif
		
		const Vec4f normal = frustum_clip_planes[z].getNormal();
		const Vec4f normal_x = copyToAll<0>(normal);
		const Vec4f normal_y = copyToAll<1>(normal);
		const Vec4f normal_z = copyToAll<2>(normal);

		const Vec4f min_x(copyToAll<0>(min_ws)); // [min_ws[0], min_ws[0], min_ws[0], min_ws[0]]
		const Vec4f max_x(copyToAll<0>(max_ws)); // [max_ws[0], max_ws[0], max_ws[0], max_ws[0]]

		const Vec4f py(_mm_shuffle_ps(min_ws.v, max_ws.v, _MM_SHUFFLE(1, 1, 1, 1))); // [min_ws[1], min_ws[1], max_ws[1], max_ws[1]]
		const Vec4f pz_(_mm_shuffle_ps(min_ws.v, max_ws.v, _MM_SHUFFLE(2, 2, 2, 2))); // [min_ws[2], min_ws[2], max_ws[2], max_ws[2]]
		const Vec4f pz(_mm_shuffle_ps(pz_.v, pz_.v, _MM_SHUFFLE(2, 0, 2, 0))); // [min_ws[2], max_ws[2], min_ws[2], max_ws[2]]

		const Vec4f dot1 = mul(normal_x, min_x) + (mul(normal_y, py) + mul(normal_z, pz));
		const Vec4f dot2 = mul(normal_x, max_x) + (mul(normal_y, py) + mul(normal_z, pz));

		const Vec4f dist = min(dot1, dot2); // smallest distances
		const Vec4f greaterv = _mm_cmpge_ps(dist.v, Vec4f(frustum_clip_planes[z].getD()).v); // distances >= plane.D ?
		const int greater = _mm_movemask_ps(greaterv.v);
	//	assert((refdist >= refD) == (greater == 15));
		if(greater == 15) // if all distances >= plane.D:
			return false;
	}

	return true;
}


bool OpenGLEngine::isObjectInCameraFrustum(const GLObject& ob)
{
	return AABBIntersectsFrustum(current_scene->frustum_clip_planes, current_scene->num_frustum_clip_planes, current_scene->frustum_aabb, ob.aabb_ws);
}


Vec4f OpenGLEngine::getCameraPositionWS() const
{
	return current_scene->cam_to_world.getColumn(3);
}


bool OpenGLEngine::getWindowCoordsForWSPos(const Vec4f& pos_ws, Vec2f& coords_out) const
{
	const Vec4f pos_cs = current_scene->world_to_camera_space_matrix * pos_ws;

	if(current_scene->camera_type == OpenGLScene::CameraType_Perspective)
	{
		const float right_ratio = pos_cs[0] / pos_cs[1];
		const float up_ratio    = pos_cs[2] / pos_cs[1];

		// NOTE: ignoring lens shift here.
		const float frac_right = right_ratio / current_scene->use_sensor_width  * current_scene->lens_sensor_dist;
		const float frac_up    = up_ratio    / current_scene->use_sensor_height * current_scene->lens_sensor_dist;

		coords_out.x = (0.5f + frac_right) * current_scene->viewport_w;
		coords_out.y = (0.5f - frac_up)    * current_scene->viewport_h;
	}
	else
	{
		// TODO
		assert(0);
		coords_out = Vec2f(0.f);
	}

	return pos_cs[1] > 0;
}


Vec4f OpenGLEngine::pixelToRayDirWS(const Vec2f& px) const
{
	const Vec4f cam_forwards = current_scene->cam_to_world.getColumn(1); // = cam_to_world * Vec4f(0,1,0,0);
	const Vec4f cam_right    = current_scene->cam_to_world.getColumn(0); // = cam_to_world * Vec4f(1,0,0,0);
	const Vec4f cam_up       = current_scene->cam_to_world.getColumn(2); // = cam_to_world * Vec4f(0,0,1,0);

	const int viewport_w = current_scene->viewport_w;
	const int viewport_h = current_scene->viewport_h;
	const float sensor_w = current_scene->use_sensor_width;
	const float sensor_h = current_scene->use_sensor_height;
	const float lens_sensor_dist = current_scene->lens_sensor_dist;

	const float s_x = sensor_w * (px.x - (float)viewport_w * 0.5f) / (float)viewport_w;
	const float s_y = sensor_h * (px.y - (float)viewport_h * 0.5f) / (float)viewport_h;

	const float r_x = s_x / lens_sensor_dist;
	const float r_y = s_y / lens_sensor_dist;

	return normalise(cam_forwards + cam_right * r_x - cam_up * r_y);
}


/*
Project a world-space point to pixel coordinates.
Returns false if the point is behind the camera.

s_x is distance left on sensor:
s_x = sensor_width * (pixel_x - gl_w/2) / gl_w

Let r_x = (cam_to_point, forw) / (cam_to_point, right)
From similar triangles,
r_x = s_x / lens_sensor_dist, where s_x is distance left on sensor.

so
r_x = sensor_width * (pixel_x - gl_w/2) / (gl_w * lens_sensor_dist)

(gl_w * lens_sensor_dist) * r_x = sensor_width * (pixel_x - gl_w/2)
gl_w * lens_sensor_dist * r_x = sensor_width * pixel_x - sensor_width * gl_w/2
gl_w * lens_sensor_dist * r_x + sensor_width * gl_w/2 = sensor_width * pixel_x

pixel_x = (gl_w * lens_sensor_dist * r_x + sensor_width * gl_w/2) / sensor_width
pixel_x = gl_w * (lens_sensor_dist * r_x + sensor_width / 2) / sensor_width;
pixel_x = gl_w * (lens_sensor_dist * r_x / sensor_width + 1/2);
pixel_x = gl_w * (lens_sensor_dist / sensor_width * r_x + 1/2);
*/
bool OpenGLEngine::worldSpacePosToPixel(const Vec4f& ws_pos, Vec2f& px_out)
{
	const Vec4f cam_pos      = current_scene->cam_to_world.getColumn(3);
	const Vec4f cam_forwards = current_scene->cam_to_world.getColumn(1); // = cam_to_world * Vec4f(0,1,0,0);
	const Vec4f cam_right    = current_scene->cam_to_world.getColumn(0); // = cam_to_world * Vec4f(1,0,0,0);
	const Vec4f cam_up       = current_scene->cam_to_world.getColumn(2); // = cam_to_world * Vec4f(0,0,1,0);

	const Vec4f cam_to_point = ws_pos - cam_pos;
	const float fwd_dist = dot(cam_to_point, cam_forwards);
	if(fwd_dist < 0.001f)
		return false;

	const float r_x =  dot(cam_to_point, cam_right) / fwd_dist;
	const float r_y = -dot(cam_to_point, cam_up)    / fwd_dist;

	const int viewport_w         = current_scene->viewport_w;
	const int viewport_h         = current_scene->viewport_h;
	const float sensor_w         = current_scene->use_sensor_width;
	const float sensor_h         = current_scene->use_sensor_height;
	const float lens_sensor_dist = current_scene->lens_sensor_dist;

	px_out.x = ((float)viewport_w * lens_sensor_dist * r_x + sensor_w * (float)viewport_w * 0.5f) / sensor_w;
	px_out.y = ((float)viewport_h * lens_sensor_dist * r_y + sensor_h * (float)viewport_h * 0.5f) / sensor_h;
	return true;
}


// If prog is not the current bound/used program, then bind it, and update current_bound_prog.
// Returns true if prog was not the current bound program, and hence the currently bound program changed.
bool OpenGLEngine::checkUseProgram(const OpenGLProgram* prog)
{
	if(prog != current_bound_prog)
	{
		ZoneScopedN("changing prog"); // Tracy profiler

		// Flush existing draw commands
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		// conPrint("---- checkUseProgram(): Changed to program " + prog->prog_name + " ----");

		assert(prog->isBuilt());
		//if(!prog->isBuilt())
		//	runtimeCheckFailed("================================ ERROR: using program that is not built! ====================================");

		prog->useProgram();
		current_bound_prog = prog;
		current_bound_prog_index = prog->program_index;

		current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.

		num_prog_changes++;

		return true;
	}
	else
		return false;
}


bool OpenGLEngine::checkUseProgram(uint32 prog_index)
{
	if(prog_index != current_bound_prog_index)
	{
		ZoneScopedN("changing prog"); // Tracy profiler

		// Flush existing draw commands
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();

		// conPrint("---- checkUseProgram(): Changed to program " + prog->prog_name + " ----");

		assert(prog->isBuilt());
		//if(!prog->isBuilt())
		//	runtimeCheckFailed("================================ ERROR: using program that is not built! ====================================");

		prog->useProgram();
		current_bound_prog = prog;
		current_bound_prog_index = prog_index;

		current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.

		num_prog_changes++;

		return true;
	}
	else
		return false;
}


// non-instancing binding
void OpenGLEngine::bindMeshData(const OpenGLMeshRenderData& mesh_data)
{
	assert(mesh_data.vbo_handle.valid());

	// Check current_bound_VAO is correct
#ifndef NDEBUG
	{
		GLuint vao = VAO::getBoundVAO();
		if(current_bound_VAO == NULL)
			runtimeCheck(vao == 0);
		else
			runtimeCheck(current_bound_VAO->handle == vao);
	}
#endif

#if DO_INDIVIDUAL_VAO_ALLOC
	VAO* vao = mesh_data.individual_vao.ptr();

	// Bind new VAO (if changed)
	if(current_bound_VAO != vao)
	{
		// conPrint("Binding to VAO " + toString(vao->handle));

		vao->bindVertexArray();
		current_bound_VAO = vao;
		num_vao_binds++;
	}

	// Check the correct buffers are still bound
	assert(mesh_data.individual_vao->getBoundVertexBuffer(0) == mesh_data.vbo_handle.vbo->bufferName());
	assert(mesh_data.individual_vao->getBoundIndexBuffer() == mesh_data.indices_vbo_handle.index_vbo->bufferName());
#else

	VertexBufferAllocator::VAOData& vao_data = vert_buf_allocator->vao_data[mesh_data.vao_data_index];

	// Get the buffers we want to use for this batch.
	const GLenum index_type = mesh_data.getIndexType();
	      VAO* vao = vao_data.vao.ptr();
	const VBO* vert_data_vbo = mesh_data.vbo_handle.vbo.ptr();
	const VBO* index_vbo = mesh_data.indices_vbo_handle.index_vbo.ptr();

	
	if(index_type != current_index_type || vao != current_bound_VAO)
	{
		// A buffer or index type has changed.  submit queued draw commands, start queueing new commands.
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		current_index_type = index_type;

		// Bind new VAO (if changed)
		if(current_bound_VAO != vao)
		{
			// conPrint("Binding to VAO " + toString(vao->handle));

			vao->bindVertexArray();
			current_bound_VAO = vao;
			num_vao_binds++;
		}
	}

	assert(current_bound_VAO == vao);

	if(vao->current_bound_vert_vbo != vert_data_vbo) // If the VAO is bound to the wrong vertex buffer:
	{
		// Submit draw commands using old vertex buffer, before we bind a new one.
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		// Bind vertex data VBO to the VAO
		glBindVertexBuffer(
			0, // binding point index
			vert_data_vbo->bufferName(), // buffer
			0, // offset - offset of the first element within the buffer
			vao->vertex_spec.attributes[0].stride // stride
		);

		vao->current_bound_vert_vbo = vert_data_vbo;
		num_vbo_binds++;
	}

	if(vao->current_bound_index_VBO != index_vbo) // If the VAO is bound to the wrong index buffer:
	{
		// Submit draw commands using old index buffer, before we bind a new one.
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		// Bind index VBO to the VAO
		index_vbo->bind();

		vao->current_bound_index_VBO = index_vbo;
		num_index_buf_binds++;
	}
#endif
}


void OpenGLEngine::bindMeshData(const GLObject& ob)
{
	VAO* vao = ob.vao;

#if DO_INDIVIDUAL_VAO_ALLOC

	assert(vao == (ob.vert_vao.nonNull() ? ob.vert_vao.ptr() : ob.mesh_data->individual_vao.ptr()));

	// Bind new VAO (if changed)
	if(current_bound_VAO != vao)
	{
		// conPrint("Binding to VAO " + toString(vao->handle));

		// A buffer or index type has changed.  submit queued draw commands, start queueing new commands.
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		vao->bindVertexArray();
		current_bound_VAO = vao;
		num_vao_binds++;
	}

	// Check the correct buffers are still bound
#ifndef NDEBUG
	if(ob.vert_vao.nonNull())
	{
		assert(ob.vert_vao->getBoundVertexBuffer(0) == ob.mesh_data->vbo_handle.vbo->bufferName());
		assert(ob.vert_vao->getBoundIndexBuffer()   == ob.mesh_data->indices_vbo_handle.index_vbo->bufferName());
	}
	else
	{
		assert(ob.mesh_data->individual_vao->getBoundVertexBuffer(0) == ob.mesh_data->vbo_handle.vbo->bufferName());
		assert(ob.mesh_data->individual_vao->getBoundIndexBuffer()   == ob.mesh_data->indices_vbo_handle.index_vbo->bufferName());
	}
#endif

	const GLenum index_type = ob.index_type_and_log2_size & 0xFFFF;
	if(index_type != current_index_type)
	{
		// A buffer or index type has changed.  submit queued draw commands, start queueing new commands.
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		current_index_type = index_type;
	}
#else

	// Check to see if we should use the object's VAO that has the instance matrix stuff

	assert(vao == (ob.vert_vao.nonNull() ? ob.vert_vao.ptr() : vert_buf_allocator->vao_data[ob.mesh_data->vao_data_index].vao.ptr()));

	// Get the buffers we want to use for this batch.
	const GLenum index_type = (GLenum)(ob.index_type_and_log2_size & 0xFFFF);
	const VBO* vert_data_vbo = ob.vert_vbo;
	const VBO* index_vbo = ob.index_vbo;

	assert(index_type == ob.mesh_data->getIndexType());
	assert(vert_data_vbo == ob.mesh_data->vbo_handle.vbo.ptr());
	assert(index_vbo == ob.mesh_data->indices_vbo_handle.index_vbo.ptr());
	assert(ob.instance_matrix_vbo_name == (ob.instance_matrix_vbo.nonNull() ? ob.instance_matrix_vbo->bufferName() : 0));

	// For instancing, always just start a new draw command, for now.
	if(use_multi_draw_indirect && (ob.instance_matrix_vbo_name != 0))
		submitBufferedDrawCommands();

	if(index_type != current_index_type || vao != current_bound_VAO)
	{
		// A buffer or index type has changed.  submit queued draw commands, start queueing new commands.
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		current_index_type = index_type;

		// Bind new VAO (if changed)
		if(current_bound_VAO != vao)
		{
			// conPrint("Binding to VAO " + toString(vao->handle) + " with index " + toString(ob.mesh_data->vao_data_index));

			vao->bindVertexArray();
			current_bound_VAO = vao;
			num_vao_binds++;
		}

		// Check current_bound_vertex_VBO is correct etc..
#ifndef NDEBUG
		/*{
			if(current_bound_vertex_VBO != NULL)
			{
				runtimeCheck(current_bound_vertex_VBO->bufferName() == vao->getBoundVertexBuffer(0));
			}

			if(current_bound_index_VBO != NULL)
			{
				runtimeCheck(current_bound_index_VBO->bufferName() == vao->getBoundIndexBuffer());
			}
		}*/
#endif
	}

	assert(current_bound_VAO == vao);

	if(vao->current_bound_vert_vbo != vert_data_vbo) // If the VAO is bound to the wrong vertex buffer:
	{
		// conPrint("Binding to vert VBO " + toString(vert_data_vbo->bufferName()));

		// Submit draw commands using old vertex buffer, before we bind a new one.
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		// Bind vertex data VBO to the VAO
		glBindVertexBuffer(
			0, // binding point index
			vert_data_vbo->bufferName(), // buffer
			0, // offset - offset of the first element within the buffer
			vao->vertex_spec.attributes[0].stride // stride
		);

		vao->current_bound_vert_vbo = vert_data_vbo;
		num_vbo_binds++;
	}

	if(vao->current_bound_index_VBO != index_vbo) // If the VAO is bound to the wrong index buffer:
	{
		// conPrint("Binding to index VBO " + toString(vert_data_vbo->bufferName()));

		// Submit draw commands using old index buffer, before we bind a new one.
		if(use_multi_draw_indirect)
			submitBufferedDrawCommands();

		// Bind index VBO to the VAO
		index_vbo->bind();

		vao->current_bound_index_VBO = index_vbo;
		num_index_buf_binds++;
	}


	// Bind instancing vertex buffer, if used
	if(ob.instance_matrix_vbo.nonNull())
	{
		assert(ob.instance_matrix_vbo_name == ob.instance_matrix_vbo->bufferName());

		glBindVertexBuffer(
			1, // binding point index
			ob.instance_matrix_vbo_name, // buffer
			0, // offset - offset of the first element within the buffer
			ob.instance_vbo_stride_B // stride
		);
	}
#endif
}


// http://www.manpagez.com/man/3/glFrustum/
static const Matrix4f frustumMatrix(GLdouble left,
	GLdouble right,
	GLdouble bottom,
	GLdouble top,
	GLdouble zNear, // zNear, zFar: Specify the distances to the near and far depth clipping planes.  Both distances must be positive.
	GLdouble zFar)
{
	double A = (right + left) / (right - left);
	double B = (top + bottom) / (top - bottom);
	double C = - (zFar + zNear) / (zFar - zNear);
	double D = - (2 * zFar * zNear) / (zFar - zNear);

	float e[16] = {
		(float)(2*zNear / (right - left)), 0, (float)A, 0,
		0, (float)(2*zNear / (top - bottom)), (float)B, 0,
		0, 0, (float)C, (float)D,
		0, 0, -1.f, 0 };

	return Matrix4f::fromRowMajorData(e);
}


// Like frustumMatrix(), but with an infinite zFar.
// This is supposedly more accurate in terms of precision - see 'Tightening the Precision of Perspective Rendering', http://www.geometry.caltech.edu/pubs/UD12.pdf
static const Matrix4f infiniteFrustumMatrix(GLdouble left,
	GLdouble right,
	GLdouble bottom,
	GLdouble top,
	GLdouble zNear) // Distance to near clipping plane (positive)
{
	double A = (right + left) / (right - left);
	double B = (top + bottom) / (top - bottom);
	//     C = -1 = -(zFar + zNear) / (zFar - zNear) as zFar goes to infinity:
	double D = -2 * zNear; // = -(2 * zFar * zNear) / (zFar - zNear) as zFar goes to infinity:

	float e[16] = {
		(float)(2*zNear / (right - left)), 0, (float)A, 0,
		0, (float)(2*zNear / (top - bottom)), (float)B, 0,
		0, 0, -1.f, (float)D,
		0, 0, -1.f, 0 };

	return Matrix4f::fromRowMajorData(e);
}


// https://msdn.microsoft.com/en-us/library/windows/desktop/dd373965(v=vs.85).aspx
static const Matrix4f orthoMatrix(GLdouble left,
	GLdouble right,
	GLdouble bottom,
	GLdouble top,
	GLdouble zNear,
	GLdouble zFar)
{
	const float t_x = (float)(-(right + left) / (right - left));
	const float t_y = (float)(-(top + bottom) / (top - bottom));
	const float t_z = (float)(-(zFar + zNear) / (zFar - zNear));

	float e[16] = {
		(float)(2 / (right - left)), 0,                           0,                            t_x,
		0,                           (float)(2 / (top - bottom)), 0,                            t_y,
		0,                           0,                           (float)(-2 / (zFar - zNear)), t_z,
		0,                           0,                           0,                            1 
	};
	
	return Matrix4f::fromRowMajorData(e);
}


static const Matrix4f diagonalOrthoMatrix(GLdouble left,
	GLdouble right,
	GLdouble bottom,
	GLdouble top,
	GLdouble zNear, // positive
	GLdouble zFar,
	double cam_z) // positive
{
	const float t_z = (float)(-(zFar + zNear) / (zFar - zNear));

	// x' = 2x / (right - left) - slope * z  + t_x   = 2x / (right - left) - z / ( right - left) + t_x = (2x - z) / (right - left) + t_x
	// y' = 2y / (top - bottom) + slope * z  + t_y
	// z' = -2z / (far - near) + t_z

	// We want x' = 0 for x = 0 and z = -cam_z
	// x' = (2x - z) / (right - left) + t_x
	// 0 = (0 - (-cam_z)) / (right - left) + t_x
	// 0 = cam_z / (right - left) + t_x
	// t_x = -cam_z / (right - left)
	const float t_x = (float)(-cam_z / (right - left));
	const float t_y = (float)( cam_z / (top - bottom));

	const float slope = (float)(1.0 / (right - left));

	const float e[16] = {
		(float)(2 / (right - left)),  0,                           -slope,                        t_x,
		0,                            (float)(2 / (top - bottom)),  slope,                        t_y,
		0,                            0,                            (float)(-2 / (zFar - zNear)), t_z,
		0,                            0,                            0,                            1
	};

	return Matrix4f::fromRowMajorData(e);
}


void OpenGLEngine::addDebugSphere(const Vec4f& centre, float radius, const Colour4f& col)
{
	GLObjectRef ob = makeSphereObject(radius, col);
	ob->ob_to_world_matrix = Matrix4f::translationMatrix(centre) * Matrix4f::uniformScaleMatrix(radius);
	debug_draw_obs.push_back(ob);
	addObject(ob);
}


void OpenGLEngine::addDebugAABB(const js::AABBox& aabb, const Colour4f& col)
{
	GLObjectRef ob = makeAABBObject(aabb.min_, aabb.max_, col);
	debug_draw_obs.push_back(ob);
	addObject(ob);
}


void OpenGLEngine::addDebugLine(const Vec4f& start_point, const Vec4f& end_point, float radius, const Colour4f& col)
{
	GLObjectRef ob = makeCylinderObject(radius, col);
	ob->ob_to_world_matrix = Matrix4f::translationMatrix(start_point) * 
		Matrix4f::constructFromVectorStatic(normalise(end_point - start_point)) *
		Matrix4f::scaleMatrix(radius, radius, start_point.getDist(end_point));
	debug_draw_obs.push_back(ob);
	addObject(ob);
}


void OpenGLEngine::addDebugPlane(const Vec4f& point_on_plane, const Vec4f& plane_normal, float plane_draw_width, const Colour4f& col)
{
	// Add arrow
	debug_draw_obs.push_back(makeArrowObject(point_on_plane, point_on_plane + plane_normal * plane_draw_width * 0.2f, 
		Colour4f(col[0], col[1], col[2], 1), /*radius scale=*/plane_draw_width * 0.2f));
	addObject(debug_draw_obs.back());

	// Add plane quad
	GLObjectRef ob = allocateObject();
	ob->mesh_data = getUnitQuadMeshData(); // A quad from (0, 0, 0) to (1, 1, 0)
	ob->materials.resize(1);
	ob->materials[0].albedo_linear_rgb = Colour3f(col[0], col[1], col[2]);
	ob->materials[0].alpha = col[3];
	ob->materials[0].transparent = col[3] < 1.f;
	ob->materials[0].simple_double_sided = true;
	ob->ob_to_world_matrix = Matrix4f::translationMatrix(point_on_plane) * Matrix4f::constructFromVectorStatic(plane_normal) * 
		Matrix4f::uniformScaleMatrix(plane_draw_width) * Matrix4f::translationMatrix(-0.5f, -0.5f, 0);
	debug_draw_obs.push_back(ob);
	addObject(ob);
}


static inline float largestDim(const js::AABBox& aabb)
{
	return horizontalMax((aabb.max_ - aabb.min_).v);
}


// glDrawElementsBaseVertex is only in OpenGL ES 3.2: https://registry.khronos.org/OpenGL-Refpages/es3/html/glDrawElementsBaseVertex.xhtml
// However basevertex should always be zero when using Emscripten, since DO_INDIVIDUAL_VAO_ALLOC will be enabled (See VertexBufferAllocator.h), so we can just use glDrawElements.
GLARE_STRONG_INLINE static void drawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices, GLint basevertex)
{
#if defined(EMSCRIPTEN)
	assert(basevertex == 0);
	glDrawElements(mode, count, type, indices);
#else
	glDrawElementsBaseVertex(mode, count, type, indices, basevertex);
#endif
}


// glDrawElementsInstancedBaseVertex is only in OpenGL ES 3.2: https://registry.khronos.org/OpenGL-Refpages/es3/html/glDrawElementsInstancedBaseVertex.xhtml
// However basevertex should always be zero when using Emscripten, since DO_INDIVIDUAL_VAO_ALLOC will be enabled (See VertexBufferAllocator.h), so we can just use glDrawElementsInstanced.
GLARE_STRONG_INLINE static void drawElementsInstancedBaseVertex(GLenum mode, GLsizei count, GLenum type, const void *indices, GLsizei instancecount, GLint basevertex)
{
#if defined(EMSCRIPTEN)
	assert(basevertex == 0);
	glDrawElementsInstanced(mode, count, type, indices, instancecount);
#else
	glDrawElementsInstancedBaseVertex(mode, count, type, indices, instancecount, basevertex);
#endif
}



// Draws a quad, with z value at far clip plane.  Clobbers depth func.
void OpenGLEngine::partiallyClearBuffer(const Vec2f& begin, const Vec2f& end)
{
	clear_buf_overlay_ob->ob_to_world_matrix =
		Matrix4f::translationMatrix(-1 + begin.x, -1 + begin.y, 1.f) * Matrix4f::scaleMatrix(2 * (end.x - begin.x), 2 * (end.y - begin.y), 1.f);

	glDepthFunc(GL_ALWAYS); // Do this to effectively disable z-test, but still have z writes.

	const OpenGLMaterial& opengl_mat = clear_buf_overlay_ob->material;

	checkUseProgram(opengl_mat.shader_prog.ptr());

	const OpenGLMeshRenderData& mesh_data = *clear_buf_overlay_ob->mesh_data;
	bindMeshData(mesh_data); // Bind the mesh data, which is the same for all batches.
	
	glUniformMatrix4fv(opengl_mat.shader_prog->model_matrix_loc, 1, false, clear_buf_overlay_ob->ob_to_world_matrix.e);

	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)mesh_data.batches[0].num_indices, mesh_data.getIndexType(), (void*)mesh_data.getBatch0IndicesTotalBufferOffset(), mesh_data.vbo_handle.base_vertex);
}


// Sorts objects into descending z order based on object-to-world z translation component.
struct OverlayObjectZComparator
{
	inline bool operator() (const OverlayObject* a, const OverlayObject* b) const
	{
		return a->ob_to_world_matrix.e[14] > b->ob_to_world_matrix.e[14];
	}
};


struct BatchDrawInfoGetKey
{
	inline uint32 operator () (const BatchDrawInfo& info) const { return info.key; }
};


void OpenGLEngine::sortBatchDrawInfos() 
{
	ZoneScopedN("sortBatchDrawInfos"); // Tracy profiler

	temp2_batch_draw_info.resizeNoCopy(temp_batch_draw_info.size());

	const int num_buckets = 6144; // As required by radixSort32BitKey().
	temp_counts.resize(num_buckets);
	
	Sort::radixSort32BitKey/*data=*/(temp_batch_draw_info.data(), /*working_space=*/temp2_batch_draw_info.data(), /*num_items=*/temp_batch_draw_info.size(), BatchDrawInfoGetKey(), temp_counts.data(), temp_counts.size());
}


void OpenGLEngine::flushDrawCommandsAndUnbindPrograms()
{
	if(use_multi_draw_indirect)
		submitBufferedDrawCommands();
	glActiveTexture(GL_TEXTURE0);
	OpenGLProgram::useNoPrograms();
	this->current_bound_prog = NULL;
	this->current_bound_prog_index = std::numeric_limits<uint32>::max();
}


struct BatchDrawInfoWithDistGetDistanceKey
{
	inline uint32 operator () (const BatchDrawInfoWithDist& info) const{ return info.dist; }
};


struct BatchDrawInfoWithDistGetKey
{
	inline uint32 operator () (const BatchDrawInfoWithDist& info) const { return info.prog_vao_key; }
};


void OpenGLEngine::sortBatchDrawInfoWithDists() 
{
	ZoneScopedN("sortBatchDrawInfoWithDists"); // Tracy profiler

	temp_batch_draw_info_dist.resizeNoCopy(batch_draw_info_dist.size());

	const int num_buckets = 6144; // As required by radixSort32BitKey().
	temp_counts.resize(num_buckets);

	// Sort first by distance
	Sort::radixSort32BitKey(/*data=*/batch_draw_info_dist.data(), /*working space=*/temp_batch_draw_info_dist.data(), /*num items=*/temp_batch_draw_info_dist.size(), 
		/*get key=*/BatchDrawInfoWithDistGetDistanceKey(), /*temp counts=*/temp_counts.data(), temp_counts.size());
	
	// Now sort by program etc.  NOTE: don't bother with this for now as currently we always use the same program
	// Sort::radixSort32BitKey(batch_draw_info_dist.data(), temp_batch_draw_info_dist.data(), temp_batch_draw_info_dist.size(), BatchDrawInfoWithDistGetKey(), temp_counts.data(), temp_counts.size());
}


// Returns num_clip_planes_used
// Because we are using a cross product to get near plane normals, we can't have multiple vertices at the same point.
static int computeShadowFrustumClipPlanes(const Vec4f frustum_verts_ws[8], const Vec4f& sun_dir, float max_shadowing_dist, Planef clip_planes_out[18])
{
	Vec4f center_p(0); // Compute point at centre of frustum
	for(int q=0; q<8; ++q)
		center_p += frustum_verts_ws[q];
	center_p *= (1 / 8.0f);

	// Compute normals of planes on each side of the view frustum
	const Vec4f top_n    = normalise(crossProduct(frustum_verts_ws[6] - frustum_verts_ws[2], frustum_verts_ws[3] - frustum_verts_ws[2]));
	const Vec4f bottom_n = normalise(crossProduct(frustum_verts_ws[0] - frustum_verts_ws[1], frustum_verts_ws[5] - frustum_verts_ws[1]));
	const Vec4f left_n   = normalise(crossProduct(frustum_verts_ws[7] - frustum_verts_ws[3], frustum_verts_ws[0] - frustum_verts_ws[3]));
	const Vec4f right_n  = normalise(crossProduct(frustum_verts_ws[5] - frustum_verts_ws[1], frustum_verts_ws[2] - frustum_verts_ws[1]));
	const Vec4f near_n   = normalise(crossProduct(frustum_verts_ws[2] - frustum_verts_ws[1], frustum_verts_ws[0] - frustum_verts_ws[1]));
	const Vec4f far_n    = normalise(crossProduct(frustum_verts_ws[4] - frustum_verts_ws[5], frustum_verts_ws[6] - frustum_verts_ws[5]));

	// Info about frustum edges
	const Vec4f edges[] = 
	{
		// normal of first adjacent plane, normal of second adjacent plane, vert on edge
		top_n,    left_n,   frustum_verts_ws[3], 
		left_n,   bottom_n, frustum_verts_ws[0],
		bottom_n, right_n,  frustum_verts_ws[1],
		right_n,  top_n,    frustum_verts_ws[2],
		near_n,   bottom_n, frustum_verts_ws[0],
		near_n,   right_n,  frustum_verts_ws[1],
		near_n,   top_n,    frustum_verts_ws[2],
		near_n,   left_n,   frustum_verts_ws[3],
		far_n,    bottom_n, frustum_verts_ws[4],
		far_n,    right_n,  frustum_verts_ws[5],
		far_n,    top_n,    frustum_verts_ws[6],
		far_n,    left_n,   frustum_verts_ws[7]
	};

	// Get clip planes on the faces of the frustum facing away from the sun, and from the faces facing the sun, which will be 
	// translated towards the sun by max_shadowing_dist.
	clip_planes_out[0] = Planef((dot(near_n,   sun_dir) > 0) ? (frustum_verts_ws[0] + sun_dir * max_shadowing_dist) : frustum_verts_ws[0], near_n);
	clip_planes_out[1] = Planef((dot(far_n,    sun_dir) > 0) ? (frustum_verts_ws[4] + sun_dir * max_shadowing_dist) : frustum_verts_ws[4], far_n);
	clip_planes_out[2] = Planef((dot(left_n,   sun_dir) > 0) ? (frustum_verts_ws[0] + sun_dir * max_shadowing_dist) : frustum_verts_ws[0], left_n);
	clip_planes_out[3] = Planef((dot(right_n,  sun_dir) > 0) ? (frustum_verts_ws[1] + sun_dir * max_shadowing_dist) : frustum_verts_ws[1], right_n);
	clip_planes_out[4] = Planef((dot(bottom_n, sun_dir) > 0) ? (frustum_verts_ws[0] + sun_dir * max_shadowing_dist) : frustum_verts_ws[0], bottom_n);
	clip_planes_out[5] = Planef((dot(top_n,    sun_dir) > 0) ? (frustum_verts_ws[3] + sun_dir * max_shadowing_dist) : frustum_verts_ws[3], top_n);

	// Get clip planes that lie on the 'extruded' edges that form the frustum silhouette as seen from the sun.
	int num_clip_planes_used = 6;
	for(int ei=0; ei<12; ++ei) // For each edge:
	{
		const Vec4f n_a = edges[ei*3 + 0]; // Normal of first face adjacent to edge
		const Vec4f n_b = edges[ei*3 + 1]; // Normal of second face adjacent to edge
		const Vec4f v   = edges[ei*3 + 2]; // Position of a vertex on edge.

		if(dot(n_a, sun_dir) * dot(n_b, sun_dir) < 0) // If edge is a silhouette edge:
		{
			const Vec4f edge_v = crossProduct(n_a, n_b); // Compute edge vector
			Vec4f plane_n = normalise(crossProduct(sun_dir, edge_v)); // Compute plane normal
			if(dot(plane_n, v - center_p) < 0) // If it's pointing inwards to the interior of the frustum, negate it.
				plane_n = -plane_n;

			clip_planes_out[num_clip_planes_used++] = Planef(v, plane_n);
		}
	}
	return num_clip_planes_used;
}


// Returns num_clip_planes_used
int OpenGLEngine::getCameraShadowMappingPlanesAndAABB(float near_dist, float far_dist, float max_shadowing_dist, Planef* shadow_clip_planes_out, js::AABBox& shadow_vol_aabb_out)
{
	assert(near_dist > 0);

	// Compute the 8 points making up the corner vertices of this slice of the view frustum
	Vec4f frustum_verts_ws[8];
	calcCamFrustumVerts(near_dist, far_dist, frustum_verts_ws);

	const int num_clip_planes_used = computeShadowFrustumClipPlanes(frustum_verts_ws, current_scene->sun_dir, max_shadowing_dist, shadow_clip_planes_out);

	js::AABBox shadow_vol_aabb = js::AABBox::emptyAABBox(); // AABB of shadow rendering volume.
	for(int z=0; z<8; ++z)
	{
		shadow_vol_aabb.enlargeToHoldPoint(frustum_verts_ws[z]);
		shadow_vol_aabb.enlargeToHoldPoint(frustum_verts_ws[z] + current_scene->sun_dir * max_shadowing_dist);
	}
	shadow_vol_aabb_out = shadow_vol_aabb;

	//if(add_debug_obs)
	//	addDebugVisForShadowFrustum(frustum_verts_ws, max_shadowing_dist, shadow_clip_planes_out, num_clip_planes_used);

	return num_clip_planes_used;
}


Matrix4f OpenGLEngine::getReverseZMatrixOrIdentity() const
{
	if(use_reverse_z)
	{
		// The usual OpenGL projection matrix and w divide maps z values to [-1, 1] after the w divide.  See http://www.songho.ca/opengl/gl_projectionmatrix.html
		// (Fragments on the near plane get mapped to -1, fragments on the far plane get mapped to +1).
		// Use a 'z-reversal matrix', to change this mapping to [0, 1] while reversing values.  (e.g. near plane gets mapped to +1, far plane gets mapped to 0).
		// See https://dev.theomader.com/depth-precision/ for details.
		// Maps (0, 0, -n, n) to (0, 0, n, n) (e.g. z=-n to +n, or +1 after divide by w) .  z=-n is near plane, (0, 0, -n, n) is result of proj_matrix * (0,0,-n,1)
		// Maps (0, 0, f, f) to (0, 0, 0, f) (e.g. z=+f to 0).  z=-f is far plane, (0, 0, f, f) is result of proj_matrix * (0,0,-f,1)
		const Matrix4f reverse_matrix(
			Vec4f(1, 0, 0, 0), // col 0
			Vec4f(0, 1, 0, 0), // col 1
			Vec4f(0, 0, -0.5f, 0), // col 2
			Vec4f(0, 0, 0.5f, 1) // col 3
		);
		return reverse_matrix;
	}
	else
		return Matrix4f::identity();
}

/*
Calculations for recovering depth values from depth buffer
----------------------------------------------------------
let 
raw_proj_matrix = 
(2n(r-l)    0         A       0)
(0          2n(t-b)   B       0)
(0          0         -1     -2n)
(0          0         -1      0)

[From infiniteFrustumMatrix()]

and
v' = raw_proj_matrix v

where v = (x, y, z, w), v' = (x', y', z', w')

Then
z' = -z -2nw   = -z - 2n
w' = -z


Case where we are using a reverse-z depth buffer:
-------------------------------------------------
let 
reverse_z_matrix = 
(1        0         0       0)
(0        1         0       0)
(0        0       -1/2      1/2)
(0        0         0       1)

[from getReverseZMatrixOrIdentity()]

and v'' = reverse_z_matrix v'
where v = (x'', y'', z'', w'')

Then
z'' = -1/2 z' + 1/2 w'
    = -1/2 (-z - 2n) + 1/2 (-z)
	= 1/2 z + n - 1/2 z = n
w'' = w'
   = -z

z_ndc = z'' / w'' = n / -z = -n / z

solving for z:

z = -n / z_ndc

z_01 = z_ndc            (Assuming glClipControl GL_ZERO_TO_ONE)
so

*************
depth = -z = -(-n / z_ndc) = n / z_ndc = n / z_01
*************
also
z_01 = n / depth


Examples:
Suppose z = -n             (fragment on near plane)
Then z_ndc = -n / (-n) = 1
z_01 = 1

Suppose z = -inf           (fragment on 'far plane')
Then z_ndc = -n / (-inf) = 0
z_01 = 0


Case where we are not using a reverse-z depth buffer:
-----------------------------------------------------

Let reverse_z_matrix = I
Then
z'' = z', w'' = w'.
z_ndc = z'' / w'' = z' / w' 
      = (-z - 2n) / -z 
      = (z + 2n) / z 
z_ndc = 1 + 2n/z

solving for z:
2n/z = z_ndc - 1
z = 2n / (z_ndc - 1)


if z_01 = (z_ndc + 1)/2        (Assuming glClipControl GL_NEGATIVE_ONE_TO_ONE, e.g. z_ndc e [-1. 1], and taking into account that the values read from depth buffer will be in [0, 1].)


z_01 = ((1 + 2n/z) + 1)/2

z_01 = (1 + 2n/z)/2 + 1/2
z_01 = 1/2 + n/z + 1/2 = 1 + n/z

solving for z:
n/z = z_01 - 1
z = n / (z_01 - 1)

*************
depth = -z = -n / (z_01 - 1)
*************

Examples:
Suppose z = -n             (near plane)
Then z_ndc = 1 + 2n/(-n) = 1 - 2 = -1
z_01 = (z_ndc + 1)/2 = (-1 + 1) / 2 = 0

Suppose z = -inf           (far plane)
Then z_ndc = 1 + 2n/(-inf) = 1 + 0 = 1
z_01 = (1 + 1)/2 = 1


Orthographic matrix case
=====================================================
raw_proj_matrix = 
(2(r-l)     0         A          -(r+l/(r-l))
(0          2(t-b)    B          (t-b))
(0          0         -2/(f-n)   -(f+n)/(f-n))
(0          0         0          1)

and
v' = raw_proj_matrix v

Then
z' = -2z/(f-n) - (f+n)/(f-n)*w    =    -2z(f-n) - (f+n)/(f-n)
w' = w = 1


Case where we are using a reverse-z depth buffer:
-------------------------------------------------

let 
reverse_z_matrix = 
(1        0         0       0)
(0        1         0       0)
(0        0       -1/2      1/2)
(0        0         0       1)

and v'' = reverse_z_matrix v'

Then
z'' = -1/2 z' + 1/2 w'
    = -1/2 (-2z/(f-n) - (f+n)/(f-n)) + 1/2 (1)
	= z/(f-n) + (1/2)(f+n)/(f-n) + 1/2
w'' = w'
   = 1

z_ndc = z'' / w'' = z/(f-n) + (1/2)(f+n)/(f-n) + 1/2
z_ndc = (z + (f+n)/2)/(f-n) + 1/2
let Q := (1/2)(f+n)/(f-n) + 1/2
then 
z_ndc = z/(f-n) + Q

solving for z:

z_ndc - Q = z/(f-n)
z = (z_ndc - Q)(f-n)


z_01 = z_ndc            (Assuming glClipControl GL_ZERO_TO_ONE)
so

depth = -z = -(z_ndc - Q)(f-n)
depth = -(z_01 - Q)(f-n)
depth = -(z_01 - [(1/2)(f+n)/(f-n) + 1/2])(f-n)
depth = -(z_01 - (1/2)(f+n)/(f-n) - 1/2)(f-n)
depth = -(z_01(f-n) - (1/2)(f+n) - (f-n)/2)
depth = -((z_01 - 1/2)(f-n) - (1/2)(f+n))

*************
depth = (1/2 - z_01)(f-n) + (f+n)/2
*************

Examples:
Suppose z = -n             (near plane)
#Then z_ndc = (f-n)*(-n) + (1/2)(f+n)/(f-n) + 1/2
z_ndc = (-n)/(f-n) + Q = (-n)/(f-n) + (1/2)(f+n)/(f-n) + 1/2
z_ndc = (-n + (1/2)(f + n))(f-n) + 1/2
z_ndc = (f/2 - n/2)(f-n) + 1/2 = ((f-n)/2)/(f-n) + 1/2 = 1


Suppose z = -f           (far plane)
z_ndc = (-f)/(f-n) + Q = (-f)/(f-n) + (1/2)(f+n)/(f-n) + 1/2
z_ndc = (-f + (1/2)(f + n))(f-n) + 1/2
z_ndc = (-f/2 + n/2)(f-n) + 1/2 = (-(f-n)/2)/(f-n) + 1/2 = 1
z_ndc = (-(f/2 - n/2))(f-n) + 1/2 = (-(f-n)/2)/(f-n) + 1/2 = -1/2 + 1/2 = 0
*/


static inline void unbindTextureFromTextureUnit(GLenum texture_target, int texture_unit_index)
{
	glActiveTexture(GL_TEXTURE0 + texture_unit_index); // Specifies which texture unit to make active
	glBindTexture(/*target=*/texture_target, /*texture=*/0);
	glActiveTexture(GL_TEXTURE0);
}


// Gets the texture target (type) from texture.
static inline void unbindTextureFromTextureUnit(const OpenGLTexture& texture, int texture_unit_index)
{
	unbindTextureFromTextureUnit(/*target=*/texture.getTextureTarget(), texture_unit_index);
}


// Bind texture to texture unit, bind texture unit to sampler.
static inline void bindTextureUnitToSampler(const OpenGLTexture& texture, int texture_unit_index, GLint sampler_uniform_location)
{
	bindTextureToTextureUnit(texture, texture_unit_index);

	glUniform1i(sampler_uniform_location, texture_unit_index);
}


#ifndef NDEBUG
static int getIntUniformVal(OpenGLProgram& prog, GLint location)
{
	assert(location >= 0);

	GLint params = 0;
	glGetUniformiv(prog.program, location, &params);
	return params;
}


static int getCurrentProgram()
{
	GLint program = 0;
	glGetIntegerv(GL_CURRENT_PROGRAM, &program);
	return program;
}


static GLuint getBoundTexture2D(int texture_unit_index)
{
	glActiveTexture(GL_TEXTURE0 + texture_unit_index);

	GLint tex_handle = 0;
	glGetIntegerv(GL_TEXTURE_BINDING_2D, &tex_handle);

	glActiveTexture(GL_TEXTURE0);
	return tex_handle;
}


[[maybe_unused]] static int getNumBoundTextures(int max_texture_unit_index)
{
	int num_bound = 0;
	for(int i=0; i<=max_texture_unit_index; ++i)
	{
		const bool tex_unit_bound = getBoundTexture2D(i) != 0;
		if(tex_unit_bound)
			num_bound++;
	}
	return num_bound;
}
#endif


static inline void assertCurrentProgramIsZero()
{
#ifndef EMSCRIPTEN // getCurrentProgram() doesn't work in Emscripten/WebGL.
	assert(getCurrentProgram() == 0);
#endif
}


class ComputeAnimatedObJointMatricesTask : public glare::Task
{
public:
	virtual void run(size_t /*thread_index*/)
	{
		while(1)
		{
			const int64 index_to_process = next_ob_i->increment();
			if(index_to_process >= (int64)animated_obs_to_process->size())
				break;

			GLObject* const ob = (*animated_obs_to_process)[index_to_process];

			const AnimationData& anim_data = ob->mesh_data->animation_data;

			if(!anim_data.animations.empty())
			{
				ob->anim_node_data.resize(anim_data.nodes.size());

				const float DEBUG_SPEED_FACTOR = 1;

				const AnimationDatum& anim_datum_a                       = *anim_data.animations        [myClamp(ob->current_anim_i, 0, (int)anim_data.animations.size() - 1)];
				const std::vector<PerAnimationNodeData>& anim_a_node_data = anim_data.per_anim_node_data[myClamp(ob->current_anim_i, 0, (int)anim_data.animations.size() - 1)];

				const int use_next_anim_i = (ob->next_anim_i == -1) ? ob->current_anim_i : ob->next_anim_i;
				const AnimationDatum& anim_datum_b                        = *anim_data.animations       [myClamp(use_next_anim_i,    0, (int)anim_data.animations.size() - 1)];
				const std::vector<PerAnimationNodeData>& anim_b_node_data = anim_data.per_anim_node_data[myClamp(use_next_anim_i,    0, (int)anim_data.animations.size() - 1)];

				const float transition_frac = (float)Maths::smoothStep<double>(ob->transition_start_time, ob->transition_end_time, current_time);

				const float unwrapped_use_in_anim_time = (current_time + (float)ob->use_time_offset) * DEBUG_SPEED_FACTOR;

				assert(anim_datum_a.anim_len > 0);
				assert(anim_datum_b.anim_len > 0);
				const float use_in_anim_time_a = Maths::floatMod(unwrapped_use_in_anim_time, anim_datum_a.anim_len);
				const float use_in_anim_time_b = Maths::floatMod(unwrapped_use_in_anim_time, anim_datum_b.anim_len);


				// For each input accessor that the animation uses, we have an array of keyframe times.
				// For each such array, find the current and next keyframe, and interpolation fraction, based on the current time.
				// Store in a AnimationKeyFrameLocation in key_frame_locs.
				//
				// We are doing 2 important optimisations here:
				// The first is that many nodes in a skeleton may use the same input accessor.  We don't want to search the keyframe times for the correct keyframe every time
				// the input accessor is used by a node, so we do the search once for the input accessor, and store the results in key_frame_locs.
				//
				// The second optimisation is that a particular animation may only use 1 or a few input accessors.
				// For example the avatar idle animation only uses input accessor 9, and there are 33 input accessors in total.
				// So for the idle animation we only need to do the keyframe search for input accessor 9, not the 32 other accessors.

				const size_t keyframe_times_size = myMax(anim_data.keyframe_times.size(), anim_datum_a.m_keyframe_times.size(), anim_datum_b.m_keyframe_times.size());
				key_frame_locs.resizeNoCopy(keyframe_times_size * 2); // keyframe times for animation a are first, then keyframe times for animation b.

				//------------------------ Compute keyframe times for animation a -------------------------
				if(transition_frac < 1.f) // At transition_frac = 1, result is fully animation b, a is used if transition_frac < 1
				{
					const js::Vector<KeyFrameTimeInfo>& keyframe_times_a = (!anim_datum_a.m_keyframe_times.empty()) ? anim_datum_a.m_keyframe_times : anim_data.keyframe_times;

					for(size_t q=0; q<anim_datum_a.used_input_accessor_indices.size(); ++q)
					{
						const int input_accessor_i = anim_datum_a.used_input_accessor_indices[q];

						const KeyFrameTimeInfo& keyframe_time_info = keyframe_times_a[input_accessor_i];
						assert(keyframe_time_info.times_size == (int)keyframe_time_info.times.size());

						const float in_anim_time = use_in_anim_time_a;
						AnimationKeyFrameLocation& key_frame_loc = key_frame_locs[input_accessor_i];

						// If keyframe times are equally spaced, we can skip the binary search stuff, and just compute the keyframes we are between directly.
						if(keyframe_time_info.equally_spaced && (keyframe_time_info.t_back == anim_datum_a.anim_len))
						{
							if(use_in_anim_time_a < keyframe_time_info.t_0)
							{
								key_frame_loc.i_0 = 0;
								key_frame_loc.i_1 = 0;
								key_frame_loc.frac = 0;
							}
							else
							{
								const float t_minus_t_0 = use_in_anim_time_a - keyframe_time_info.t_0;
								assert(t_minus_t_0 >= 0);

								int index = (int)(t_minus_t_0 * keyframe_time_info.recip_spacing);

								const float frac = (t_minus_t_0 - (float)index * keyframe_time_info.spacing) * keyframe_time_info.recip_spacing; // Fraction of way through frame
								assert(frac >= -0.001f && frac < 1.001f);

								if(index >= keyframe_time_info.times_size)
									index = 0;

								int next_index = index + 1;
								if(next_index >= keyframe_time_info.times_size)
									next_index = 0;

								key_frame_loc.i_0 = index;
								key_frame_loc.i_1 = next_index;
								key_frame_loc.frac = frac;
							}
						}
						else
						{
							const std::vector<float>& time_vals = keyframe_time_info.times;

							if(keyframe_time_info.times_size != 0)
							{
								if(keyframe_time_info.times_size == 1)
								{
									key_frame_loc.i_0 = 0;
									key_frame_loc.i_1 = 0;
									key_frame_loc.frac = 0;
								}
								else
								{
									assert(time_vals.size() >= 2);

									// TODO: use incremental search based on the position last frame, instead of using upper_bound.  (or combine)

									/*
									frame 0                     frame 1                        frame 2                      frame 3
									|----------------------------|-----------------------------|-----------------------------|-------------------------> time
									^                            ^            ^                ^
									cur_frame_i                             in_anim_time
									index                        next_index
									*/

									// Find current frame
									auto res = std::upper_bound(time_vals.begin(), time_vals.end(), in_anim_time); // "Finds the position of the first element in an ordered range that has a value that is greater than a specified value"
									int next_index = (int)(res - time_vals.begin());
									assert(next_index >= 0 && next_index <= (int)time_vals.size());
									int index = next_index - 1;
									assert(index >= -1 && index < (int)time_vals.size());

									next_index = myMin(next_index, keyframe_time_info.times_size - 1);
									assert(next_index >= 0 && next_index < (int)time_vals.size());

									if(index < 0) // This is the case when use_in_anim_time_a < t_0.  In this case we want to clamp the output values to the keyframe 0 values.
									{
										key_frame_loc.i_0 = 0;
										key_frame_loc.i_1 = 0;
										key_frame_loc.frac = 0;
									}
									else
									{
										const float index_time = time_vals[index];

										float frac;
										frac = (in_anim_time - index_time) / (time_vals[next_index] - index_time);

										if(!(frac >= 0 && frac <= 1)) // TEMP: handle NaNs
											frac = 0;

										key_frame_loc.i_0 = index;
										key_frame_loc.i_1 = next_index;
										key_frame_loc.frac = frac;
									}
								}
							}
						}
					}
				}

				//------------------------ Compute keyframe times for animation b -------------------------
				if(transition_frac > 0.f) // At transition_frac = 0, result is fully animation a, b is used if transition_frac > 0
				{
					const js::Vector<KeyFrameTimeInfo>& keyframe_times_b = (!anim_datum_b.m_keyframe_times.empty()) ? anim_datum_b.m_keyframe_times : anim_data.keyframe_times;

					for(size_t q=0; q<anim_datum_b.used_input_accessor_indices.size(); ++q)
					{
						const int input_accessor_i = anim_datum_b.used_input_accessor_indices[q];

						const KeyFrameTimeInfo& keyframe_time_info = keyframe_times_b[input_accessor_i];
						assert(keyframe_time_info.times_size == (int)keyframe_time_info.times.size());

						const float in_anim_time = use_in_anim_time_b;
						AnimationKeyFrameLocation& key_frame_loc = key_frame_locs[keyframe_times_size + input_accessor_i]; // The keyframe_times_size offset is to get keyframe locations for animation b.

						// If keyframe times are equally spaced, we can skip the binary search stuff, and just compute the keyframes we are between directly.
						if(keyframe_time_info.equally_spaced && (keyframe_time_info.t_back == anim_datum_b.anim_len))
						{
							if(in_anim_time < keyframe_time_info.t_0)
							{
								key_frame_loc.i_0 = 0;
								key_frame_loc.i_1 = 0;
								key_frame_loc.frac = 0;
							}
							else
							{
								const float t_minus_t_0 = in_anim_time - keyframe_time_info.t_0;
								assert(t_minus_t_0 >= 0);

								int index = (int)(t_minus_t_0 * keyframe_time_info.recip_spacing);

								const float frac = (t_minus_t_0 - (float)index * keyframe_time_info.spacing) * keyframe_time_info.recip_spacing; // Fraction of way through frame
								assert(frac >= -0.001f && frac < 1.001f);

								if(index >= keyframe_time_info.times_size)
									index = 0;

								int next_index = index + 1;
								if(next_index >= keyframe_time_info.times_size)
									next_index = 0;

								key_frame_loc.i_0 = index;
								key_frame_loc.i_1 = next_index;
								key_frame_loc.frac = frac;
							}
						}
						else
						{
							const std::vector<float>& time_vals = keyframe_time_info.times;

							if(keyframe_time_info.times_size != 0)
							{
								if(keyframe_time_info.times_size == 1)
								{
									key_frame_loc.i_0 = 0;
									key_frame_loc.i_1 = 0;
									key_frame_loc.frac = 0;
								}
								else
								{
									assert(time_vals.size() >= 2);

									// Find current frame
									auto res = std::upper_bound(time_vals.begin(), time_vals.end(), in_anim_time); // "Finds the position of the first element in an ordered range that has a value that is greater than a specified value"
									int next_index = (int)(res - time_vals.begin());
									assert(next_index >= 0 && next_index <= (int)time_vals.size());
									int index = next_index - 1;
									assert(index >= -1 && index < (int)time_vals.size());

									next_index = myMin(next_index, keyframe_time_info.times_size - 1);
									assert(next_index >= 0 && next_index < (int)time_vals.size());

									if(index < 0) // This is the case when use_in_anim_time_b < t_0.  In this case we want to clamp the output values to the keyframe 0 values.
									{
										key_frame_loc.i_0 = 0;
										key_frame_loc.i_1 = 0;
										key_frame_loc.frac = 0;
									}
									else
									{
										const float index_time = time_vals[index];

										float frac;
										frac = (in_anim_time - index_time) / (time_vals[next_index] - index_time);

										if(!(frac >= 0 && frac <= 1)) // TEMP: handle NaNs
											frac = 0;

										key_frame_loc.i_0 = index;
										key_frame_loc.i_1 = next_index;
										key_frame_loc.frac = frac;
									}
								}
							}
						}
					}
				}

				node_matrices.resizeNoCopy(anim_data.sorted_nodes.size()); // A temp buffer to store node transforms that we can look up parent node transforms in.

				const js::Vector<js::Vector<Vec4f, 16> >& output_data_a = (!anim_datum_a.m_output_data.empty()) ? anim_datum_a.m_output_data : anim_data.output_data;
				const js::Vector<js::Vector<Vec4f, 16> >& output_data_b = (!anim_datum_b.m_output_data.empty()) ? anim_datum_b.m_output_data : anim_data.output_data;

				for(size_t n=0; n<anim_data.sorted_nodes.size(); ++n)
				{
					const int node_i = anim_data.sorted_nodes[n];
					const AnimationNodeData& node_data = anim_data.nodes[node_i];
					const PerAnimationNodeData& node_a = anim_a_node_data[node_i];
					const PerAnimationNodeData& node_b = anim_b_node_data[node_i];

					Vec4f trans_a = node_data.trans;
					Vec4f trans_b = node_data.trans;
					Quatf rot_a   = node_data.rot;
					Quatf rot_b   = node_data.rot;
					Vec4f scale_a = node_data.scale;
					Vec4f scale_b = node_data.scale;

					if(transition_frac < 1.f) // At transition_frac = 1, result is fully animation b, a is used if transition_frac < 1
					{
						if(node_a.translation_input_accessor >= 0)
						{
							//conPrint("anim_datum_a: " + anim_datum_a.name + "," + toString(anim_data.keyframe_times[node_a.translation_input_accessor].back()));

							const int i_0    = key_frame_locs[node_a.translation_input_accessor].i_0;
							const int i_1    = key_frame_locs[node_a.translation_input_accessor].i_1;
							const float frac = key_frame_locs[node_a.translation_input_accessor].frac;

							// read translation values from output accessor.
							const Vec4f trans_0 = (output_data_a[node_a.translation_output_accessor])[i_0];
							const Vec4f trans_1 = (output_data_a[node_a.translation_output_accessor])[i_1];
							trans_a = Maths::lerp(trans_0, trans_1, frac); // TODO: handle step interpolation, cubic lerp etc..
						}

						if(node_a.rotation_input_accessor >= 0)
						{
							const int i_0    = key_frame_locs[node_a.rotation_input_accessor].i_0;
							const int i_1    = key_frame_locs[node_a.rotation_input_accessor].i_1;
							const float frac = key_frame_locs[node_a.rotation_input_accessor].frac;

							// read rotation values from output accessor
							const Quatf rot_0 = Quatf((output_data_a[node_a.rotation_output_accessor])[i_0]);
							const Quatf rot_1 = Quatf((output_data_a[node_a.rotation_output_accessor])[i_1]);
							rot_a = Quatf::nlerp(rot_0, rot_1, frac);
						}

						if(node_a.scale_input_accessor >= 0)
						{
							const int i_0    = key_frame_locs[node_a.scale_input_accessor].i_0;
							const int i_1    = key_frame_locs[node_a.scale_input_accessor].i_1;
							const float frac = key_frame_locs[node_a.scale_input_accessor].frac;

							// read scale values from output accessor
							const Vec4f scale_0 = (output_data_a[node_a.scale_output_accessor])[i_0];
							const Vec4f scale_1 = (output_data_a[node_a.scale_output_accessor])[i_1];
							scale_a = Maths::lerp(scale_0, scale_1, frac);
						}
					}

					if(transition_frac > 0.f) // At transition_frac = 0, result is fully animation a, b is used if transition_frac > 0
					{
						if(node_b.translation_input_accessor >= 0)
						{
							const int i_0    = key_frame_locs[keyframe_times_size + node_b.translation_input_accessor].i_0; // The keyframe_times_size offset is to get keyframe locations for animation b.
							const int i_1    = key_frame_locs[keyframe_times_size + node_b.translation_input_accessor].i_1;
							const float frac = key_frame_locs[keyframe_times_size + node_b.translation_input_accessor].frac;

							// read translation values from output accessor.
							const Vec4f trans_0 = (output_data_b[node_b.translation_output_accessor])[i_0];
							const Vec4f trans_1 = (output_data_b[node_b.translation_output_accessor])[i_1];
							trans_b = Maths::lerp(trans_0, trans_1, frac); // TODO: handle step interpolation, cubic lerp etc..
						}

						if(node_b.rotation_input_accessor >= 0)
						{
							const int i_0    = key_frame_locs[keyframe_times_size + node_b.rotation_input_accessor].i_0;
							const int i_1    = key_frame_locs[keyframe_times_size + node_b.rotation_input_accessor].i_1;
							const float frac = key_frame_locs[keyframe_times_size + node_b.rotation_input_accessor].frac;

							// read rotation values from output accessor
							const Quatf rot_0 = Quatf((output_data_b[node_b.rotation_output_accessor])[i_0]);
							const Quatf rot_1 = Quatf((output_data_b[node_b.rotation_output_accessor])[i_1]);
							rot_b = Quatf::nlerp(rot_0, rot_1, frac);
						}

						if(node_b.scale_input_accessor >= 0)
						{
							const int i_0    = key_frame_locs[keyframe_times_size + node_b.scale_input_accessor].i_0;
							const int i_1    = key_frame_locs[keyframe_times_size + node_b.scale_input_accessor].i_1;
							const float frac = key_frame_locs[keyframe_times_size + node_b.scale_input_accessor].frac;

							// read scale values from output accessor
							const Vec4f scale_0 = (output_data_b[node_b.scale_output_accessor])[i_0];
							const Vec4f scale_1 = (output_data_b[node_b.scale_output_accessor])[i_1];
							scale_b = Maths::lerp(scale_0, scale_1, frac);
						}
					}

					GLObjectAnimNodeData& ob_anim_node_data_i = ob->anim_node_data[node_i];

					const Vec4f trans = Maths::lerp(trans_a, trans_b, transition_frac);
					const Quatf anim_rot = Quatf::nlerp(rot_a, rot_b, transition_frac);
					const Quatf rot = select(ob_anim_node_data_i.procedural_rot, anim_rot, bitcastToVec4f(Vec4i(ob_anim_node_data_i.procedural_rot_mask)));
					const Vec4f scale = Maths::lerp(scale_a, scale_b, transition_frac);

					const Matrix4f rot_mat = rot.toMatrix();

					const Matrix4f TRS(
						rot_mat.getColumn(0) * copyToAll<0>(scale),
						rot_mat.getColumn(1) * copyToAll<1>(scale),
						rot_mat.getColumn(2) * copyToAll<2>(scale),
						setWToOne(trans));

					const Matrix4f last_pre_proc_to_object = (node_data.parent_index == -1) ? TRS : (node_matrices[node_data.parent_index] * node_data.retarget_adjustment * TRS); // Transform without procedural_transform applied
					const Matrix4f node_transform = last_pre_proc_to_object * ob->anim_node_data[node_i].procedural_transform;

					node_matrices[node_i] = node_transform;

					ob_anim_node_data_i.last_pre_proc_to_object = last_pre_proc_to_object;
					ob_anim_node_data_i.last_rot = rot;
					ob_anim_node_data_i.node_hierarchical_to_object = node_transform;
				}
			}
			else // else if anim_data.animations.empty():
			{
				if(!anim_data.joint_nodes.empty()) // If we have a skin, but no animations, just use the default trans, rot, scales.
				{
					const size_t num_nodes = anim_data.nodes.size();
					node_matrices.resizeNoCopy(num_nodes);
					ob->anim_node_data.resize(num_nodes);

					for(size_t n=0; n<anim_data.sorted_nodes.size(); ++n)
					{
						const int node_i = anim_data.sorted_nodes[n];
						const AnimationNodeData& node_data = anim_data.nodes[node_i];
						const Vec4f trans = node_data.trans;
						const Quatf rot = node_data.rot;
						const Vec4f scale = node_data.scale;

						const Matrix4f rot_mat = rot.toMatrix();
						const Matrix4f TRS(
							rot_mat.getColumn(0) * copyToAll<0>(scale),
							rot_mat.getColumn(1) * copyToAll<1>(scale),
							rot_mat.getColumn(2) * copyToAll<2>(scale),
							setWToOne(trans));

						const Matrix4f last_pre_proc_to_object = (node_data.parent_index == -1) ? TRS : (node_matrices[node_data.parent_index] * TRS);
						const Matrix4f node_transform = last_pre_proc_to_object * ob->anim_node_data[node_i].procedural_transform;

						node_matrices[node_i] = node_transform;

						ob->anim_node_data[node_i].node_hierarchical_to_object = node_transform;
					}
				}
			}

			const size_t joint_nodes_size = anim_data.joint_nodes.size();
			if(!anim_data.animations.empty() || (joint_nodes_size > 0))
			{
				ob->joint_matrices.resizeNoCopy(joint_nodes_size);

				for(size_t i=0; i<joint_nodes_size; ++i)
				{
					const int node_i = anim_data.joint_nodes[i];

					ob->joint_matrices[i] = node_matrices[node_i] * anim_data.nodes[node_i].inverse_bind_matrix;

					//conPrint("joint_matrices[" + toString(i) + "]: (joint node: " + toString(node_i) + ", '" + anim_data.nodes[node_i].name + "')");
					//conPrint(ob->joint_matrices[i].toString());
				}
			}
		}
	}

	float current_time;
	glare::AtomicInt* next_ob_i;
	js::Vector<GLObject*, 16>* animated_obs_to_process;

	// Some temporary vectors:
	js::Vector<Matrix4f, 16> node_matrices;
	js::Vector<AnimationKeyFrameLocation, 16> key_frame_locs;
};


void OpenGLEngine::addDebugLinesForFrustum(const Vec4f* frustum_verts_ws, const Vec4f& t, float line_rad, const Colour4f& line_col)
{
	addDebugLine(frustum_verts_ws[0] + t, frustum_verts_ws[1] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[1] + t, frustum_verts_ws[2] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[2] + t, frustum_verts_ws[3] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[3] + t, frustum_verts_ws[0] + t, line_rad, line_col);

	addDebugLine(frustum_verts_ws[4] + t, frustum_verts_ws[5] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[5] + t, frustum_verts_ws[6] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[6] + t, frustum_verts_ws[7] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[7] + t, frustum_verts_ws[4] + t, line_rad, line_col);

	addDebugLine(frustum_verts_ws[0] + t, frustum_verts_ws[4] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[1] + t, frustum_verts_ws[5] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[2] + t, frustum_verts_ws[6] + t, line_rad, line_col);
	addDebugLine(frustum_verts_ws[3] + t, frustum_verts_ws[7] + t, line_rad, line_col);
}


void OpenGLEngine::addDebugVisForShadowFrustum(const Vec4f frustum_verts_ws[8], float max_shadowing_dist, const Planef clip_planes[18], int /*num_clip_planes_used*/)
{
#if BUILD_TESTS
	// Draw frustum with spheres at vertices and lines/cylinders along edges.
	// We will also draw a translated frustum along the sun direction by max_shadowing_dist.
	const float line_rad = frustum_verts_ws[0].getDist(frustum_verts_ws[4]) * 0.004f;
	const Colour4f line_col(1,0,0,1);
	addDebugLinesForFrustum(frustum_verts_ws, /*translation=*/Vec4f(0.f),                   line_rad, line_col);
	addDebugLinesForFrustum(frustum_verts_ws, /*translation=*/current_scene->sun_dir * max_shadowing_dist, line_rad, line_col);

	const Colour4f extension_line_col(1,0,0,0.5f);
	for(int q=0; q<8; ++q)
		addDebugLine(frustum_verts_ws[q], frustum_verts_ws[q] + current_scene->sun_dir * max_shadowing_dist, line_rad, extension_line_col);

	for(int q=0; q<8; ++q)
		addDebugSphere(frustum_verts_ws[q], /*radius*/0.1f, Colour4f(1,0,0,1));


	// Draw clip planes
	Vec4f center_p(0); // Compute point at centre of frustum
	for(int q=0; q<8; ++q)
		center_p += frustum_verts_ws[q];
	center_p *= (1 / 8.0f);

	for(int q=0; q<6/*num_clip_planes_used*/; ++q)
	{
		addDebugPlane(clip_planes[q].closestPointOnPlane(center_p), clip_planes[q].getNormal(), 
			/*plane draw width=*/frustum_verts_ws[0].getDist(frustum_verts_ws[4]) * 1.5f,
			(q < 6) ? Colour4f(0.3f, 0.8f, 0.3f, 0.3f) : Colour4f(0.3f, 0.3f, 0.8f, 0.3f));
	}
#endif
}


// The env program used when capturing probes.  RENDER_SUN_AND_SKY is forced off, which strips the sun disc,
// clouds and aurora from env_frag_shader.glsl, leaving just the sky map lookup.
// The sun disc drawn for the background is deliberately not radiometric - see the sunscale fudge in
// env_frag_shader.glsl - and in any case the sun subtends far less than one capture texel, so it has to be
// excluded here and applied analytically per-fragment instead.
OpenGLProgramRef OpenGLEngine::buildProbeCaptureEnvProgram()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_env, ProgramKeyArgs()));

	// RENDER_SUN_AND_SKY is already in preprocessor_defines, so undefine it before redefining.
	const std::string no_sun_defs = "\n#undef RENDER_SUN_AND_SKY\n#define RENDER_SUN_AND_SKY 0\n";

	OpenGLProgramRef prog = new OpenGLProgram(
		"probe_capture_env",
		new OpenGLShader(shaders_dir + "/env_vert_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_vert_structs + no_sun_defs, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/env_frag_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_frag_structs + no_sun_defs, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	addProgram(prog);
	prog->uses_phong_uniforms = true;
	prog->uses_vert_uniform_buf_obs = true;

	getUniformLocations(prog);
	setStandardTextureUnitUniformsForProgram(*prog);
	bindCommonVertUniformBlocksToProgram(prog);

	checkUniformBlockSize(prog, "PhongUniforms", sizeof(PhongUniforms));

	if(!binding_point_layout_qualifier_support)
	{
		bindUniformBlockToProgram(prog, "PhongUniforms",			PHONG_UBO_BINDING_POINT_INDEX);
		bindUniformBlockToProgram(prog, "MaterialCommonUniforms",	MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
	}

	return prog;
}


OpenGLProgramRef OpenGLEngine::buildProbeDebugProg()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_blur_ssao, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc. for frag_utils_glsl.

	OpenGLProgramRef prog = new OpenGLProgram(
		"probe_debug",
		new OpenGLShader(shaders_dir + "/probe_debug_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/probe_debug_frag_shader.glsl", version_directive, key_defs + preprocessor_defines + frag_utils_glsl, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	getUniformLocations(prog);
	addProgram(prog);

	probe_debug_sphere_pos_radius_location = prog->getUniformLocation("probe_sphere_pos_radius");
	probe_debug_probe_index_location       = prog->getUniformLocation("probe_index");

	return prog;
}


// The vertex shader doesn't use the engine's lighting, and is built without the engine's preprocessor defines: those set
// a mediump default on WebGL, which is too coarse for world-space particle positions.
OpenGLProgramRef OpenGLEngine::buildParticleDrawProgram(const OpenGLProgramExtraArgs& extra_args)
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_blur_ssao, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc. for frag_utils_glsl.

	OpenGLProgramRef prog = new OpenGLProgram(
		"particle_draw", // finishBuildingProg() matches on this name.
		new OpenGLShader(shaders_dir + "/particle_vert_shader.glsl", version_directive, /*preprocessor defines=*/std::string(), GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/particle_frag_shader.glsl", version_directive, key_defs + preprocessor_defines_with_common_frag_structs, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/!parallel_shader_compile_support,
		extra_args
	);
	addProgram(prog);

	if(prog->isBuilt()) // Else finishBuildingProg() does this once linking has finished.
		doPostBuildForParticleDrawProgram(prog);

	return prog;
}


void OpenGLEngine::doPostBuildForParticleDrawProgram(OpenGLProgramRef prog)
{
	getUniformLocations(prog);
	setStandardTextureUnitUniformsForProgram(*prog);
	if(!binding_point_layout_qualifier_support)
		bindUniformBlockToProgram(prog, "MaterialCommonUniforms", MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
}


void OpenGLEngine::bindParticleTexture(const OpenGLTexture& texture)
{
	bindTextureToPhongTextureUnit(texture, DIFFUSE_TEXTURE_UNIT_INDEX); // setStandardTextureUnitUniformsForProgram() in doPostBuildForParticleDrawProgram() points diffuse_tex at this unit.
}


// Draw a small sphere at each grid probe, shaded by looking that probe up in the direction of the sphere normal.
// Called from draw() with the main render framebuffer bound, so the spheres get the scene's exposure.
void OpenGLEngine::drawProbeDebugSpheres(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	DebugGroup debug_group("drawProbeDebugSpheres");

	probe_debug_prog->useProgram();
	setSharedUniformsForProg(*probe_debug_prog, view_matrix, proj_matrix);

	bindTextureUnitToSampler(*irradiance_probes->irradiance_tex, PROBE_IRRADIANCE_TEXTURE_UNIT_INDEX,
		probe_debug_prog->uniform_locations.probe_irradiance_tex_location);

	// No face culling: makeSphereMesh() winds its triangles so that the outward-facing surface is the back face
	// under the default GL_CCW front convention, and for a closed convex sphere with depth testing the near
	// surface wins anyway, so there is nothing to gain from getting the cull direction right.
	glDisable(GL_CULL_FACE);

	bindMeshData(*sphere_meshdata);

	const float radius = irradiance_probes->grid_spacing * 0.15f;

	for(int z=0; z<irradiance_probes->grid_dims[2]; ++z)
	for(int y=0; y<irradiance_probes->grid_dims[1]; ++y)
	for(int x=0; x<irradiance_probes->grid_dims[0]; ++x)
	{
		const Vec4f pos = irradiance_probes->gridProbePos(x, y, z);

		glUniform4f(probe_debug_sphere_pos_radius_location, pos[0], pos[1], pos[2], radius);
		glUniform1i(probe_debug_probe_index_location, irradiance_probes->gridProbeIndex(x, y, z)); // Toroidal, so not a plain linear index.

		drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)sphere_meshdata->batches[0].num_indices, sphere_meshdata->getIndexType(),
			(void*)sphere_meshdata->getBatch0IndicesTotalBufferOffset(), sphere_meshdata->vbo_handle.base_vertex);
	}

	flushDrawCommandsAndUnbindPrograms();
}


// The probe members of MaterialCommonUniforms are present whether or not probes are enabled, so that the block
// layout does not depend on the setting.  They are just left zeroed when there are no probes.
void OpenGLEngine::setProbeGridUniforms(MaterialCommonUniforms& common_uniforms)
{
	if(irradianceProbesEnabled())
	{
		common_uniforms.probe_grid_origin = Vec4f(irradiance_probes->grid_origin[0], irradiance_probes->grid_origin[1], irradiance_probes->grid_origin[2],
			irradiance_probes->grid_spacing);
		common_uniforms.probe_grid_dims[0] = irradiance_probes->grid_dims[0];
		common_uniforms.probe_grid_dims[1] = irradiance_probes->grid_dims[1];
		common_uniforms.probe_grid_dims[2] = irradiance_probes->grid_dims[2];
		common_uniforms.probe_grid_dims[3] = IrradianceProbes::FIRST_GRID_PROBE_INDEX;
	}
	else
	{
		common_uniforms.probe_grid_origin = Vec4f(0.f);
		common_uniforms.probe_grid_dims[0] = common_uniforms.probe_grid_dims[1] = common_uniforms.probe_grid_dims[2] = common_uniforms.probe_grid_dims[3] = 0;
	}
}


// Capture and convolve every grid probe in one go.  Blocking, so only for debugging - normal operation goes
// through updateProbes().
//
// Now that captures shade from the grid, one call is one bounce iteration, not a finished result: from a cleared
// atlas it gives directly visible sky plus directly sunlit surfaces, and each further call adds a bounce.
// Enclosed spaces need several - the fraction of converged indirect after n calls is roughly 1 - albedo^n, so a
// room at albedo 0.7 is still only two thirds of the way there after 3.  Call clearProbeIrradianceAtlas() first
// to restart the sequence rather than continuing it.
void OpenGLEngine::captureProbeGrid(const Vec4f& grid_centre)
{
	runtimeCheck(irradianceProbesEnabled());

	DebugGroup debug_group("captureProbeGrid");

	Timer timer;

	irradiance_probes->setGridCentre(grid_centre);
	irradiance_probes->markAllProbesForCapture();

	for(int z=0; z<irradiance_probes->grid_dims[2]; ++z)
	for(int y=0; y<irradiance_probes->grid_dims[1]; ++y)
	for(int x=0; x<irradiance_probes->grid_dims[0]; ++x)
	{
		captureProbe(irradiance_probes->gridProbePos(x, y, z));
		convolveProbeCaptureToTile(irradiance_probes->gridProbeIndex(x, y, z));
		irradiance_probes->markProbeCaptured(x, y, z);
	}

	conPrint("captureProbeGrid: captured " + toString(irradiance_probes->numGridProbes()) + " probes in " + timer.elapsedStringNSigFigs(4));
}


// Recentre the probe window on the camera and recapture a few of the stale probes.  Called once per frame.
//
// Scrolling the window only invalidates the newly exposed slab, because atlas slots are assigned toroidally, so
// steady movement costs a slab per cell crossed rather than the whole volume.
void OpenGLEngine::updateProbes()
{
	if(!probe_updates_enabled || (max_probe_captures_per_frame <= 0))
		return;

	const Vec4f campos_ws = current_scene->cam_to_world.getColumn(3);

	irradiance_probes->setGridCentre(campos_ws);

	if(!irradiance_probes->anyProbesNeedCapture())
		return;

	DebugGroup debug_group("updateProbes");

	for(int i=0; i<max_probe_captures_per_frame; ++i)
	{
		int x, y, z;
		if(irradiance_probes->nextProbeToCapture(campos_ws, x, y, z) < 0)
			break;

		captureProbe(irradiance_probes->gridProbePos(x, y, z));
		convolveProbeCaptureToTile(irradiance_probes->gridProbeIndex(x, y, z));
		irradiance_probes->markProbeCaptured(x, y, z);
	}
}


OpenGLProgramRef OpenGLEngine::buildProbeConvolveProg()
{
	const std::string key_defs = preprocessorDefsForKey(ProgramKey(ProgramKey::ProgramName_blur_ssao, ProgramKeyArgs())); // Needed to define MATERIALISE_EFFECT to 0 etc. for frag_utils_glsl.

	OpenGLProgramRef prog = new OpenGLProgram(
		"probe_convolve",
		new OpenGLShader(shaders_dir + "/blur_ssao_vert_shader.glsl", version_directive, key_defs + preprocessor_defines, GL_VERTEX_SHADER),
		new OpenGLShader(shaders_dir + "/probe_convolve_frag_shader.glsl", version_directive, key_defs + preprocessor_defines + frag_utils_glsl, GL_FRAGMENT_SHADER),
		getAndIncrNextProgramIndex(),
		/*wait for build to complete=*/true
	);
	getUniformLocations(prog);
	addProgram(prog);

	probe_convolve_capture_tex_location       = prog->getUniformLocation("capture_tex");
	probe_convolve_capture_depth_tex_location = prog->getUniformLocation("capture_depth_tex");
	probe_convolve_tile_origin_location       = prog->getUniformLocation("probe_tile_origin");
	probe_convolve_depth_mode_location        = prog->getUniformLocation("convolve_depth");
	probe_convolve_near_clip_location         = prog->getUniformLocation("capture_near_clip_dist");
	probe_convolve_max_dist_location          = prog->getUniformLocation("max_probe_distance");

	// The face basis is fixed, so upload it once here.  IrradianceProbes is the single source of truth for it:
	// the capture view matrices are built from the same function.
	float basis[18 * 3];
	for(int face=0; face<6; ++face)
	{
		Vec4f face_forward, face_right, face_up;
		IrradianceProbes::getCaptureFaceBasis(face, face_forward, face_right, face_up);

		const Vec4f axes[3] = { face_forward, face_right, face_up };
		for(int a=0; a<3; ++a)
			for(int c=0; c<3; ++c)
				basis[(face*3 + a)*3 + c] = axes[a][c];
	}

	prog->useProgram();
	glUniform3fv(prog->getUniformLocation("capture_face_basis"), /*count=*/18, basis);
	OpenGLProgram::useNoPrograms();

	return prog;
}


// Convolve the current probe capture into probe 'probe_index's irradiance and depth tiles.
void OpenGLEngine::convolveProbeCaptureToTile(int probe_index)
{
	runtimeCheck(irradianceProbesEnabled());

	DebugGroup debug_group("convolveProbeCaptureToTile");

	irradiance_probes->irradiance_framebuffer->bindForDrawing();

	glDisable(GL_BLEND);
	glDisable(GL_DEPTH_TEST);
	glDepthMask(GL_FALSE);

	probe_convolve_prog->useProgram();

	bindTextureUnitToSampler(*irradiance_probes->capture_tex,       /*texture_unit_index=*/0, /*sampler_uniform_location=*/probe_convolve_capture_tex_location);
	bindTextureUnitToSampler(*irradiance_probes->capture_depth_tex, /*texture_unit_index=*/1, /*sampler_uniform_location=*/probe_convolve_capture_depth_tex_location);

	glUniform1f(probe_convolve_near_clip_location, current_scene->near_draw_dist);

	// Beyond this a surface is far enough away that it should not influence the visibility test.  1.5 probe
	// spacings is enough to cover a neighbouring probe with margin.
	glUniform1f(probe_convolve_max_dist_location, irradiance_probes->grid_spacing * 1.5f);

	bindMeshData(*unit_quad_meshdata);

	for(int depth_mode=0; depth_mode<2; ++depth_mode)
	{
		int tile_x, tile_y, tile_w, tile_h;
		if(depth_mode != 0)
			irradiance_probes->getDepthTileRect(probe_index, tile_x, tile_y, tile_w, tile_h);
		else
			irradiance_probes->getIrradianceTileRect(probe_index, tile_x, tile_y, tile_w, tile_h);

		glViewport(tile_x, tile_y, tile_w, tile_h);

		glUniform2f(probe_convolve_tile_origin_location, (float)tile_x, (float)tile_y);
		glUniform1i(probe_convolve_depth_mode_location, depth_mode);

		drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(),
			(void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);
	}

	flushDrawCommandsAndUnbindPrograms();

	glDepthMask(GL_TRUE);
	glEnable(GL_DEPTH_TEST);

	FrameBuffer::unbind();
}


// Copy the per-cascade depth bias scales into the uniform struct.  Selects the static depth texture with
// cur_static_depth_tex, the same way the static tex matrices are selected, so a cascade's bias and its matrix always
// come from the same volume fit.
// shadow_mapping may be null, in which case the scales are zeroed - nothing samples a depth map then anyway.
static void setShadowCascadeBiasScaleUniforms(MaterialCommonUniforms& uniforms, const ShadowMapping* shadow_mapping)
{
	uniforms.dynamic_cascade_bias_scales = Vec4f(0.f);
	uniforms.static_cascade_bias_scales  = Vec4f(0.f);
	if(shadow_mapping)
	{
		for(int i = 0; i < ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES; ++i)
			uniforms.dynamic_cascade_bias_scales[i] = shadow_mapping->dynamic_cascade_bias_scale[i];
		for(int i = 0; i < ShadowMapping::NUM_STATIC_DEPTH_TEXTURES; ++i)
			uniforms.static_cascade_bias_scales[i] = shadow_mapping->static_cascade_bias_scale[shadow_mapping->cur_static_depth_tex * ShadowMapping::NUM_STATIC_DEPTH_TEXTURES + i];
	}
}


// Render the 6 cube faces around probe_pos into the capture texture.
// capture_radius bounds how far out geometry is gathered, so the cost scales with local scene complexity rather
// than with the size of the world.
void OpenGLEngine::captureProbe(const Vec4f& probe_pos, float capture_radius)
{
	runtimeCheck(irradianceProbesEnabled());

	DebugGroup debug_group("captureProbe");
	TracyGpuZone("captureProbe");

	// This can be called outside draw() (e.g. from the debug UI), after post-processing passes have bound other textures to the phong texture units.
	invalidatePhongTextureBindings();

	// setSharedUniformsForProg() asserts that the standard textures are bound to their standard texture units.
	// That only holds during the object draw passes - by the time a frame has finished, post processing has bound
	// its own textures over those units - so re-establish it here rather than requiring callers to run at a
	// particular point in the frame.
	bindStandardTexturesToTextureUnits();

	// drawBackgroundEnvMap() and the object draw passes choose their framebuffer from these, so point them at
	// the capture target for the duration.  Same approach as drawToBufferAndReturnImageMap().
	const bool old_render_to_main_framebuffer = current_scene->render_to_main_render_framebuffer;
	const Reference<FrameBuffer> old_target_frame_buffer = this->target_frame_buffer;
	current_scene->render_to_main_render_framebuffer = false;
	this->target_frame_buffer = irradiance_probes->capture_framebuffer;

	// Swap in the sun-less env program.
	const Reference<OpenGLProgram> old_env_shader_prog = current_scene->env_ob->materials[0].shader_prog;
	current_scene->env_ob->materials[0].shader_prog = probe_capture_env_prog;

	// Gather geometry within capture_radius of the probe.  Culling is by the frustum AABB only, with no clip
	// planes, so the same draw list serves all 6 faces and each face's own clipping is left to the rasteriser.
	const int old_num_frustum_clip_planes = current_scene->num_frustum_clip_planes;
	const js::AABBox old_frustum_aabb = current_scene->frustum_aabb;
	current_scene->num_frustum_clip_planes = 0;
	current_scene->frustum_aabb = js::AABBox(probe_pos - Vec4f(capture_radius, capture_radius, capture_radius, 0),
		                                     probe_pos + Vec4f(capture_radius, capture_radius, capture_radius, 0));

	// 90 degree field of view, with the same depth convention as the main render so that geometry drawn here
	// later depth-tests correctly.
	const double z_near = current_scene->near_draw_dist;
	const double z_far  = current_scene->max_draw_dist;
	const Matrix4f proj_matrix = getReverseZMatrixOrIdentity() * frustumMatrix(-z_near, z_near, -z_near, z_near, z_near, z_far);

	// This runs outside the normal frame flow, so establish the state it depends on rather than inheriting
	// whatever the last pass left behind.  Matches what the main object passes assume.
	glEnable(GL_SCISSOR_TEST); // Confine the per-face clear to that face's rect.
	glDisable(GL_BLEND);
	glDisable(GL_CULL_FACE); // Off for the whole capture - see rebuildObjectProbeCaptureBatches().  drawProbeCaptureBatches() re-establishes this after drawBackgroundEnvMap().
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);
	glDepthFunc(use_reverse_z ? GL_GREATER : GL_LESS);

	// Reuse the main render's shadow texture matrices.  They map world space to shadow texture space, so they do
	// not depend on the capture's view matrix and carry over unchanged.
	//
	// What does not carry over is the cascade selection: getShadowMappingSunVisFactor() picks a cascade from
	// -pos_cs.z, which here is distance from the probe rather than from the camera, so it would choose a cascade
	// whose depth map covers somewhere else entirely.  The dynamic cascades make that fatal, being fitted to the
	// main camera's view frustum.  So during a capture the shaders take getProbeCaptureSunVisFactor() instead,
	// which always reads static cascade 0 - an axis-aligned box centred on the camera, large enough to contain
	// the whole probe grid in any direction.  This matters more than it looks: with captures now shading from the
	// grid, a sunlit patch of floor is the dominant indirect source for an enclosed space, so getting its
	// shadowing wrong throws off the whole room.
	//
	// The cost is that only static geometry casts shadows into the grid.  A probe volume placed far from the
	// camera would still need its own shadow render.
	Matrix4f shadow_tex_matrices[ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES + ShadowMapping::NUM_STATIC_DEPTH_TEXTURES];
	if(current_scene->shadow_mapping)
	{
		for(int i = 0; i < ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES; ++i)
			shadow_tex_matrices[i] = current_scene->shadow_mapping->dynamic_tex_matrix[i];
		for(int i = 0; i < ShadowMapping::NUM_STATIC_DEPTH_TEXTURES; ++i)
			shadow_tex_matrices[ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES + i] =
				current_scene->shadow_mapping->static_tex_matrix[current_scene->shadow_mapping->cur_static_depth_tex * ShadowMapping::NUM_STATIC_DEPTH_TEXTURES + i];
	}
	else
		for(int i = 0; i < ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES + ShadowMapping::NUM_STATIC_DEPTH_TEXTURES; ++i)
			shadow_tex_matrices[i] = Matrix4f::identity();

	for(int face=0; face<6; ++face)
	{
		int face_x, face_y, face_w, face_h;
		IrradianceProbes::getCaptureFaceRect(face, face_x, face_y, face_w, face_h);

		glViewport(face_x, face_y, face_w, face_h);
		glScissor(face_x, face_y, face_w, face_h);

		irradiance_probes->capture_framebuffer->bindForDrawing();

		glClearColor(0.f, 0.f, 0.f, 0.f);
		glClearDepthf(use_reverse_z ? 0.f : 1.f);
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

		const Matrix4f face_view_matrix = IrradianceProbes::getCaptureFaceViewMatrix(face, probe_pos);

		// The object vertex shaders, and env_vert_shader.glsl, take view_matrix from SharedVertUniforms, not from per-program
		// uniforms, so this block has to be rewritten per face too.
		{
			SharedVertUniforms vert_uniforms;
			vert_uniforms.proj_matrix = proj_matrix;
			vert_uniforms.view_matrix = face_view_matrix;
			vert_uniforms.campos_ws = probe_pos;
			vert_uniforms.vert_sundir_ws = current_scene->sun_dir;
			vert_uniforms.grass_pusher_sphere_pos = current_scene->grass_pusher_sphere_pos;
			vert_uniforms.vert_uniforms_time = current_time;
			vert_uniforms.wind_strength = current_scene->wind_strength;
			vert_uniforms.padding_0 = vert_uniforms.padding_1 = 0;

			this->shared_vert_uniform_buf_ob->updateData(/*dest offset=*/0, &vert_uniforms, sizeof(SharedVertUniforms));
		}

		// The material shaders read the view matrix, camera position and flags from MaterialCommonUniforms, so
		// rewrite it for this face.  Duplicated from draw() rather than shared, so no restore is needed: draw()
		// rewrites both blocks unconditionally at the start of every frame.
		{
			MaterialCommonUniforms common_uniforms;
			common_uniforms.frag_view_matrix = face_view_matrix;
			common_uniforms.sundir_cs = face_view_matrix * current_scene->sun_dir;
			common_uniforms.sundir_ws = current_scene->sun_dir;
			common_uniforms.caustic_right_ws = causticRightWS(current_scene->sun_dir);
			common_uniforms.caustic_up_ws = crossProduct(current_scene->sun_dir, common_uniforms.caustic_right_ws);
			common_uniforms.sun_spec_rad_times_solid_angle = current_scene->sun_spec_rad_times_solid_angle * 1.0e-9f;
			common_uniforms.sky_av_spec_rad         = current_scene->sky_av_spec_rad         * 1.0e-9f;
			common_uniforms.sun_and_sky_av_spec_rad = current_scene->sun_and_sky_av_spec_rad * 1.0e-9f;
			common_uniforms.air_scattering_coeffs = current_scene->air_scattering_coeffs;
			common_uniforms.mat_common_campos_ws = probe_pos;
			common_uniforms.near_clip_dist = current_scene->near_draw_dist;
			common_uniforms.far_clip_dist = current_scene->max_draw_dist;
			common_uniforms.time = current_time;
			common_uniforms.l_over_w = 0.5f; // 90 degree field of view: half-width 1 at distance 1.
			common_uniforms.l_over_h = 0.5f;
			common_uniforms.w_over_l = 2.f;
			common_uniforms.h_over_l = 2.f;
			common_uniforms.env_phi = current_scene->sun_phi;
			common_uniforms.water_level_z = current_scene->water_level_z;
			setWaterUniforms(common_uniforms, current_scene->water_turbidity);
			common_uniforms.camera_type = (int)OpenGLScene::CameraType_Perspective;

			// DO_SSAO_FLAG is deliberately not set: the SSAO textures are sized for the main viewport and hold the
			// main camera's view, so they are meaningless here.
			//
			// USE_PROBE_GRID_FLAG is set, so fragments shade with the grid as it currently stands.  That makes each
			// capture one iteration of a bounce: with the atlas zeroed, the first capture of a probe sees only
			// directly visible sky plus directly sunlit surfaces, the next adds a bounce off what those lit, and so
			// on.  Sampling the global sky probe instead - which is what this did before - shades every interior
			// surface with full unoccluded sky irradiance, which is why a room with a small opening captured to
			// uniformly light grey walls.
			//
			// The grid is both read and written here, one probe at a time, so this is Gauss-Seidel rather than
			// Jacobi: a probe's result depends on which of its neighbours were recaptured before it.  That is
			// deliberate - it converges faster than double buffering the atlas, and the fixed point is the same.
			// The transient asymmetry is what the convolve blend is for.
			common_uniforms.mat_common_flags = (current_scene->cloud_shadows ? CLOUD_SHADOWS_FLAG : 0) | (use_probe_irradiance ? USE_PROBE_IRRADIANCE_FLAG : 0) |
				(use_probe_grid ? USE_PROBE_GRID_FLAG : 0) | (use_probe_visibility ? USE_PROBE_VISIBILITY_FLAG : 0) | DOING_PROBE_CAPTURE_FLAG | (current_scene->draw_water ? DRAW_WATER_FLAG : 0);

			common_uniforms.cloud_layer_mid_z = (current_scene->cloud_settings.bottom_z + current_scene->cloud_settings.top_z) * 0.5f;

			setShadowCascadeBiasScaleUniforms(common_uniforms, current_scene->shadow_mapping.ptr());

			for(int i = 0; i < ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES + ShadowMapping::NUM_STATIC_DEPTH_TEXTURES; ++i)
				common_uniforms.frag_shadow_texture_matrix[i] = shadow_tex_matrices[i];

			setProbeGridUniforms(common_uniforms);

			this->material_common_uniform_buf_ob->updateData(/*dest offset=*/0, &common_uniforms, sizeof(MaterialCommonUniforms));
		}

		drawBackgroundEnvMap(face_view_matrix, proj_matrix);

		drawProbeCaptureBatches(face_view_matrix, proj_matrix);
	}

	glDisable(GL_SCISSOR_TEST);
	glDepthMask(GL_TRUE); // Leave the state the main passes expect to find.

	current_scene->num_frustum_clip_planes = old_num_frustum_clip_planes;
	current_scene->frustum_aabb = old_frustum_aabb;
	current_scene->env_ob->materials[0].shader_prog = old_env_shader_prog;
	this->target_frame_buffer = old_target_frame_buffer;
	current_scene->render_to_main_render_framebuffer = old_render_to_main_framebuffer;

	FrameBuffer::unbind();
}


#if !defined(EMSCRIPTEN)
// Debug: read back a float framebuffer and write it as both an EXR and a normalised PNG.
// glReadPixels with GL_FLOAT does the half-float conversion for us.
void OpenGLEngine::debugDumpFloatFrameBuffer(FrameBuffer& framebuffer, int w, int h, const std::string& path)
{
	js::Vector<float, 16> read_pixels(w * h * 4, 0.f);

	framebuffer.bindForReading();
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	glReadPixels(0, 0, w, h, GL_RGBA, GL_FLOAT, read_pixels.data());
	setReadFrameBufferToDefault();

	// glReadPixels returns rows bottom-up; both image writers want top-down.  Flip once here so the EXR and the
	// PNG agree with each other.
	js::Vector<float, 16> pixels(w * h * 4, 0.f);
	for(int y=0; y<h; ++y)
		std::memcpy(&pixels[y * w * 4], &read_pixels[(h - 1 - y) * w * 4], w * 4 * sizeof(float));

	EXRDecoder::saveImageToEXR(pixels.data(), w, h, /*num_channels_in_buffer=*/4, /*save_alpha_channel=*/true, path, /*layer_name=*/"", EXRDecoder::SaveOptions());

	// Also write a normalised 8-bit PNG, since the EXR needs a viewer that handles float.  Auto-exposed to the
	// brightest texel so it is legible whatever the absolute radiance scale is - this is for judging structure
	// and orientation, not for reading values off.
	//float max_component = 0.f;
	//for(int i=0; i<w*h; ++i)
	//	for(int c=0; c<3; ++c)
	//		max_component = myMax(max_component, pixels[i*4 + c]);
	//
	//const float scale = (max_component > 0.f) ? (1.f / max_component) : 1.f;
	const float scale = 2.f;

	js::Vector<uint8, 16> png_pixels(w * h * 3, 0);
	for(int i=0; i<w*h; ++i)
		for(int c=0; c<3; ++c)
			png_pixels[i*3 + c] = (uint8)(std::pow(myClamp(pixels[i*4 + c] * scale, 0.f, 1.f), 1.f / 2.2f) * 255.f + 0.5f);

	const std::string png_path = ::eatExtension(path) + "png";
	PNGDecoder::write(png_pixels.data(), (unsigned int)w, (unsigned int)h, /*N=*/3, /*bits_per_channel=*/8, png_path);

	conPrint("Wrote " + path + " and " + png_path + ", scale: " + toString(scale));
}


void OpenGLEngine::debugDumpProbeCapture(const std::string& path)
{
	runtimeCheck(irradianceProbesEnabled());

	debugDumpFloatFrameBuffer(*irradiance_probes->capture_framebuffer, IrradianceProbes::CAPTURE_FACE_RES * 6, IrradianceProbes::CAPTURE_FACE_RES, path);
}


// The lat-long map reflective materials read the clouds from.  Useful for telling whether a reflection that
// doesn't match the sky is the map's fault or the lookup's.
void OpenGLEngine::debugDumpCloudEnvMap(const std::string& path)
{
	if(cloud_env_framebuffer.isNull())
		throw glare::Exception("No cloud env map: volumetric clouds are not enabled.");

	debugDumpFloatFrameBuffer(*cloud_env_framebuffer, (int)cloud_env_texture->xRes(), (int)cloud_env_texture->yRes(), path);
}


void OpenGLEngine::debugDumpProbeAtlas(const std::string& path)
{
	runtimeCheck(irradianceProbesEnabled());

	debugDumpFloatFrameBuffer(*irradiance_probes->irradiance_framebuffer, irradiance_probes->atlas_w, irradiance_probes->atlas_h, path);
}
#endif


// Zero every tile in the irradiance atlas.
// Since captures now shade from the grid, an uncaptured tile is not just missing data, it is an input to the
// next capture that reads it: the texture is allocated with no data, so without this the first captures of a
// scene would bounce undefined values around the grid.  Zero is the right starting point - the grid then
// converges upwards, one bounce per round of captures, rather than starting too bright and having to decay.
// Wipes the global sky probe tile as well, hence the re-bake request; it is regenerated in draw().
void OpenGLEngine::clearProbeIrradianceAtlas()
{
	runtimeCheck(irradianceProbesEnabled());

	DebugGroup debug_group("clearProbeIrradianceAtlas");

	irradiance_probes->irradiance_framebuffer->bindForDrawing();

	// glClear is bounded by the scissor rect, not the viewport, so the scissor is the only state that matters
	// here - a rect left set by another pass would spare part of the atlas.
	glDisable(GL_SCISSOR_TEST);

	glClearColor(0.f, 0.f, 0.f, 0.f);
	glClear(GL_COLOR_BUFFER_BIT);

	FrameBuffer::unbind();

	global_sky_probe_needs_bake = true;
}


// Rewrite the global sky probe tile from cosine_env_tex.  Cheap: a single quad the size of one tile.
void OpenGLEngine::bakeGlobalSkyProbe()
{
	DebugGroup debug_group("bakeGlobalSkyProbe");

	int tile_x, tile_y, tile_w, tile_h;
	irradiance_probes->getIrradianceTileRect(IrradianceProbes::GLOBAL_SKY_PROBE_INDEX, tile_x, tile_y, tile_w, tile_h);

	irradiance_probes->irradiance_framebuffer->bindForDrawing();

	glViewport(tile_x, tile_y, tile_w, tile_h);

	glDepthMask(GL_FALSE);
	glDisable(GL_DEPTH_TEST);

	probe_bake_from_cubemap_prog->useProgram();

	// The bake is self-contained, so use texture unit 0 (the scratch unit) rather than reserving a unit for a
	// texture that is only read here.
	bindTextureUnitToSampler(*this->cosine_env_tex, /*texture_unit_index=*/0, /*sampler_uniform_location=*/probe_bake_source_cube_tex_location);

	glUniform2f(probe_bake_tile_origin_location, (float)tile_x, (float)tile_y);

	// Baked into the tile so the lookups take a world space direction.  Any change to sun_phi goes through
	// setSunDir(), which clears loaded_maps_for_sun_dir and so routes through loadMapsForSunDir(), which sets
	// global_sky_probe_needs_bake - so the tile cannot be left holding a stale rotation.
	glUniform1f(probe_bake_env_phi_location, current_scene->sun_phi);

	bindMeshData(*unit_quad_meshdata);
	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(),
		(void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);

	flushDrawCommandsAndUnbindPrograms();

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);

	FrameBuffer::unbind();
}


void OpenGLEngine::draw()
{
	ZoneScopedC(0x33FF33); // Tracy profiler.  Set green colour for zone.
	TracyGpuZone("OpenGLEngine::draw");
	TracyGpuCollect;
	DebugGroup debug_group("draw()");

	if(!init_succeeded)
		return;

	OpenGLScene* const cur_scene = this->current_scene.ptr();

	if(query_profiling_enabled && cur_scene->collect_stats)
	{
#if EMSCRIPTEN
		buffered_total_timer->recordBegin();
#else
		start_query->recordTimestamp();
#endif
	}
	next_gpu_section = 0;
	invalidatePhongTextureBindings(); // Textures may have been bound to the phong texture units, or deleted, since the last frame.
	cpu_section_timer.reset();
	cpu_section_begin_time = 0;

	Timer draw_method_timer;

	glActiveTexture(GL_TEXTURE0);
	glUseProgram(0);
	VAO::unbind();
	current_bound_VAO = NULL;
	assertCurrentProgramIsZero();

	cur_scene->frame_num++;

	// Insert a fence covering everything issued in this context during the previous frame, and return to the vertex/index
	// buffer allocators any blocks that were freed in a frame the GPU has now finished with.  See VertexBufferAllocator.h.
	if(vert_buf_allocator)
		vert_buf_allocator->frameEnded();

	// Applies any completed splat depth sorts and kicks off new ones.  Has to run after the frame's camera transform has
	// been set, which it has by the time draw() is called, and before drawSplatClouds() reads the clouds' bounds.
	splat_renderer->think();

	// Advances the particle simulation for this frame, before anything reads the state buffers it writes.  Runs here
	// rather than in drawParticles() because it binds buffers for transform feedback, which mustn't happen in the
	// middle of a pass that has vertex data of its own bound.
	particle_renderer->think();
	VAO::unbind(); // think() may have bound VAOs of its own, or returned early (e.g. while its shaders are compiling) leaving the previous binding, so make the binding match current_bound_VAO.
	current_bound_VAO = NULL;



	if(settings.shadow_mapping && !cur_scene->shadow_mapping)
	{
		// Create shadow mapping depth maps and frame buffers
		cur_scene->shadow_mapping = new ShadowMapping();
		cur_scene->shadow_mapping->init(this);
	}

	//================= Process became_unused_tex_keys =================
	processBecameUnusedTexKeys();

	//================= Check if any building programs are done. =================
	for(auto it = building_progs.begin(); it != building_progs.end(); )
	{
		OpenGLProgram* prog = *it;
		if(prog->checkLinkingDone())
		{
			it = building_progs.erase(it);

			try
			{
				finishBuildingProg(prog);
			}
			catch(glare::Exception& e)
			{
				conPrint("Error building program: " + e.what());
			}
		}
		else
			++it;
	}


	//================= Run scatter compute shader to update data on GPU (not used currently) =================
	if(data_updates_buffer.nonEmpty())
	{
#if !defined(OSX) && !defined(EMSCRIPTEN)
		assert(data_updates_buffer.dataSizeBytes() <= data_updates_ssbo->byteSize());

		data_updates_ssbo->invalidateBufferData();

		data_updates_ssbo->updateData(/*dest offset=*/0, data_updates_buffer.data(), data_updates_buffer.dataSizeBytes());

		// Execute compute shader
		const size_t num_updates = data_updates_buffer.dataSizeBytes() / sizeof(DataUpdateStruct);

		scatter_data_prog->useProgram();
		glDispatchCompute(/*num groups x=*/(GLuint)num_updates, 1, 1);
		OpenGLProgram::useNoPrograms();

		glMemoryBarrier(GL_SHADER_STORAGE_BARRIER_BIT); // Make sure all writes to per_object_data have finished.


		data_updates_buffer.clear();
#endif
	}


	//if(frame_num % 100 == 0)	checkMDIGPUDataCorrect();

	if(!cur_scene->loaded_maps_for_sun_dir && cur_scene->env_ob.nonNull())
	{
		try
		{
			loadMapsForSunDir();
			assert(cur_scene->loaded_maps_for_sun_dir);
		}
		catch(glare::Exception& e)
		{
			conPrint("Error: " + e.what());
			if(print_output)
				print_output->print("ERROR: " + e.what());
			this->cosine_env_tex = this->fbm_tex; // Avoid crash with null cosine_env_tex
			this->specular_env_tex = this->fbm_tex;

			cur_scene->loaded_maps_for_sun_dir = true; // Don't try and repeatedly load the maps
		}
	}

	//================= If the ShaderFileWatcherThread has detected that a shader file has changed, reload all shaders. =================
#if BUILD_TESTS
	if(shader_file_changed)
	{
		conPrint("------------------------------------------- Reloading shaders -------------------------------------------");

		progs.clear(); // Clear built-program cache
		building_progs.clear();

		if(reload_shaders_callback)
			reload_shaders_callback->reloadShaders();

		try
		{
			this->vert_utils_glsl = FileUtils::readEntireFileTextMode(shaders_dir + "/vert_utils.glsl");
			this->frag_utils_glsl = FileUtils::readEntireFileTextMode(shaders_dir + "/frag_utils.glsl");

			this->preprocessor_defines_with_common_vert_structs = preprocessor_defines;
			preprocessor_defines_with_common_vert_structs += FileUtils::readEntireFileTextMode(shaders_dir + "/common_vert_structures.glsl");
			preprocessor_defines_with_common_vert_structs += vert_utils_glsl;

			this->preprocessor_defines_with_common_frag_structs = preprocessor_defines;
			preprocessor_defines_with_common_frag_structs += FileUtils::readEntireFileTextMode(shaders_dir + "/common_frag_structures.glsl");
			preprocessor_defines_with_common_frag_structs += frag_utils_glsl;
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading vert_utils_glsl etc.: " + e.what());
		}

		// Try and reload env shader
		OpenGLProgramRef new_env_prog;
		try
		{
			new_env_prog = buildEnvProgram();
			env_prog = new_env_prog;
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading env prog: " + e.what());
		}

		try
		{
			buildDownsizeAndBlurPrograms();
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading downsize and blur progs: " + e.what());
		}

		try
		{
			buildFogPostProcessProg();
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading fog prog: " + e.what());
		}

		try
		{
			if(settings.volumetric_clouds_support)
				buildVolumetricCloudProgs();
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading volumetric cloud progs: " + e.what());
		}

		try
		{
			if(settings.irradiance_probes_support)
				probe_debug_prog = buildProbeDebugProg();
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading downsize and blur progs: " + e.what());
		}

		// Try and reload draw-aurora shader
		try
		{
			this->draw_aurora_tex_prog = buildAuroraProgram();
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading aurora prog: " + e.what());
		}

		// Try and reload compute_ssao_prog
		try
		{
			if(settings.ssao)
			{
				this->compute_ssao_prog = buildComputeSSAOProg();
				this->blur_ssao_prog = buildBlurSSAOProg();
				ssr_blur_pyramid->build(*this, MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
				this->prepass_resolve_prog = buildPrepassResolveProg();
			}
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading build SSAO prog: " + e.what());
		}
		
		// Try and reload final_imaging_prog
		try
		{
			this->final_imaging_prog = buildFinalImagingProg();
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while reloading build final_imaging_prog: " + e.what());
		}

		// Reload shaders on all objects
		for(auto z = scenes.begin(); z != scenes.end(); ++z)
		{
			OpenGLScene* scene = z->ptr();
			for(auto it = scene->objects.begin(); it != scene->objects.end(); ++it)
			{
				GLObject* const object = it->ptr();
				for(size_t i=0; i<object->materials.size(); ++i)
				{
					assignShaderProgToMaterial(object->materials[i], object->mesh_data->has_vert_colours, /*uses instancing=*/object->instance_matrix_vbo.nonNull(), object->mesh_data->usesSkinning(), object->mesh_data->has_vert_tangents,
						object->mesh_data->position_w_is_oct16_normal);

					object->materials[i].uniform_flags = computeUniformFlagsForMat(object->materials[i], *object->mesh_data);
				}

				rebuildDenormalisedDrawData(*object);
				rebuildObjectDepthDrawBatches(*object);
			}

			// If built successfully, assign to env ob
			if(scene->env_ob.nonNull() && new_env_prog.nonNull())
				scene->env_ob->materials[0].shader_prog = new_env_prog;
		}

		shader_file_changed = 0;
	}
#endif

	//PerformanceAPI_BeginEvent("draw", NULL, PERFORMANCEAPI_DEFAULT_COLOR);

	// Some other code (e.g. Qt) may have bound some other buffer since the last draw() call.  So reset all this stuff.
	current_index_type = 0;
	current_bound_prog = NULL;
	current_bound_prog_index = std::numeric_limits<uint32>::max();
	current_bound_VAO = NULL;
	current_uniforms_ob = NULL;

	// checkForOpenGLErrors(); // Just for Mac

	this->num_indices_submitted = 0;
	//this->num_face_groups_submitted = 0;
	//this->num_aabbs_submitted = 0;


	double anim_update_duration = 0;


	// Unload unused textures if we have exceeded our texture mem usage budget.
	trimTextureUsage();


	//=============== Process materialise_objects - objects showing materialise effect ===============
	// Update materialise_lower_z and materialise_upper_z for the object.
	// Also remove any objects whose materialise effect has finished from the materialise_objects set.
	{
		ZoneScopedN("Materialise"); // Tracy profiler
		for(auto it = cur_scene->materialise_objects.begin(); it != cur_scene->materialise_objects.end(); )
		{
			GLObject* ob = it->ptr();
			bool materialise_still_active = false;
			for(size_t z=0; z<ob->materials.size(); ++z)
			{
				OpenGLMaterial& mat = ob->materials[z];
				if(mat.materialise_effect)
				{
					mat.materialise_lower_z = ob->aabb_ws.min_[2];
					mat.materialise_upper_z = ob->aabb_ws.max_[2];
					updateMaterialDataOnGPU(*ob, z);
					if(current_time - mat.materialise_start_time > 1.0)
					{
						// Materialise effect has finished
						mat.materialise_effect = false;
						assignShaderProgToMaterial(mat, ob->mesh_data->has_vert_colours, /*uses instancing=*/ob->instance_matrix_vbo.nonNull(), ob->mesh_data->usesSkinning(), ob->mesh_data->has_vert_tangents, ob->mesh_data->position_w_is_oct16_normal);

						mat.uniform_flags = computeUniformFlagsForMat(mat, *ob->mesh_data);

						rebuildDenormalisedDrawData(*ob);
						rebuildObjectDepthDrawBatches(*ob);
					}
					else
						materialise_still_active = true;
				}
			}
			if(!materialise_still_active)
				it = cur_scene->materialise_objects.erase(it); // Erase object from set and advance iterator to next elem in set (or end if none)
			else
				++it;
		}
	}


	//=============== Set animated objects state (update bone matrices etc.) ===========

	// We will only compute updated animation data for objects (current joint matrices), if the object is in a view frustum that extends some distance from the camera,
	// or may cast a shadow into that frustum a little distance.
	Planef anim_shadow_clip_planes[18];
	int num_anim_shadow_clip_planes_used;
	js::AABBox anim_shadow_vol_aabb;
	{
		const float near_dist = 0.2f; // Needs to be > 0 for computeShadowFrustumClipPlanes() to work properly.
		const float far_dist = 200.f;
		const float max_shadowing_dist = 30.f;
		num_anim_shadow_clip_planes_used = getCameraShadowMappingPlanesAndAABB(near_dist, far_dist, max_shadowing_dist, /*shadow_clip_planes_out=*/anim_shadow_clip_planes, /*shadow_vol_aabb_out=*/anim_shadow_vol_aabb);
	}

	const Vec4f campos_ws = this->getCameraPositionWS();
	Timer anim_profile_timer;
	uint32 num_animated_obs_processed = 0;
	if(!cur_scene->animated_objects.empty())
	{
		ZoneScopedN("Animated objects"); // Tracy profiler

		animated_obs_to_process.resize(0);
		for(auto it = cur_scene->animated_objects.begin(); it != cur_scene->animated_objects.end(); ++it)
		{
			GLObject* const ob = it->getPointer();

			bool visible_and_large_enough = AABBIntersectsFrustum(anim_shadow_clip_planes, num_anim_shadow_clip_planes_used, anim_shadow_vol_aabb, ob->aabb_ws);
			if(visible_and_large_enough)
			{
				// Don't update anim data for object if it is too small as seen from the camera.
				const float ob_w = largestDim(ob->aabb_ws);
				const float recip_dist = (ob->aabb_ws.centroid() - campos_ws).fastApproxRecipLength();
				const float proj_len = ob_w * recip_dist;
				visible_and_large_enough = proj_len > 0.01f;
			}

			const bool process = visible_and_large_enough || ob->joint_matrices.empty(); // If the joint matrices are empty we need to compute them at least once, so they don't contain garbage data that is read from.
			if(process)
				animated_obs_to_process.push_back(ob);
		}
		num_animated_obs_processed = (uint32)animated_obs_to_process.size();


		if(!animated_obs_to_process.empty())
		{
			const size_t num_animated_ob_tasks = myClamp(animated_obs_to_process.size(), (size_t)1, high_priority_task_manager->getNumThreads());

			while(animated_objects_tasks.size() < num_animated_ob_tasks)
				animated_objects_tasks.push_back(new ComputeAnimatedObJointMatricesTask());

			animated_objects_task_group->tasks.resize(num_animated_ob_tasks);

			glare::AtomicInt next_ob_i(0);

			for(size_t t=0; t<num_animated_ob_tasks; ++t)
			{
				ComputeAnimatedObJointMatricesTask* task = animated_objects_tasks[t].downcastToPtr<ComputeAnimatedObJointMatricesTask>();
				//task->processed = 0;
				task->current_time = this->current_time;
				task->next_ob_i = &next_ob_i;
				task->animated_obs_to_process = &animated_obs_to_process;

				animated_objects_task_group->tasks[t] = task;
			}

			high_priority_task_manager->runTaskGroup(animated_objects_task_group);
		}


		// Create/update debug visualisation of the joints
		if(false)
		{
			for(size_t z=0; z<animated_obs_to_process.size(); ++z)
			{
				const GLObject* ob = animated_obs_to_process[z];
				const AnimationData& anim_data = ob->mesh_data->animation_data;
				if(!anim_data.animations.empty() || !anim_data.joint_nodes.empty())
				{
					std::vector<GLObjectRef>& joint_obs = debug_joint_obs[ob];
					if(joint_obs.empty())
					{
						joint_obs.resize(anim_data.nodes.size());
						for(size_t node_i=0; node_i<anim_data.nodes.size(); ++node_i)
						{
							if(node_i == 27)
							{
								joint_obs[node_i] = new GLObject();
								joint_obs[node_i]->mesh_data = MeshPrimitiveBuilding::make3DBasisArrowMesh(*vert_buf_allocator); // Base will be at origin, tip will lie at (1, 0, 0)
								joint_obs[node_i]->materials.resize(3);
								joint_obs[node_i]->materials[0].albedo_linear_rgb = Colour3f(0.9f, 0.1f, 0.1f);
								joint_obs[node_i]->materials[1].albedo_linear_rgb = Colour3f(0.1f, 0.9f, 0.1f);
								joint_obs[node_i]->materials[2].albedo_linear_rgb = Colour3f(0.1f, 0.1f, 0.9f);
								joint_obs[node_i]->ob_to_world_matrix = Matrix4f::translationMatrix(1000, 0, 0);
					
								addObject(joint_obs[node_i]);
							}
						}
					}

					// Set location of debug joint visualisation objects
					for(size_t node_i=0; node_i<anim_data.nodes.size(); ++node_i)
						if(joint_obs[node_i])
						{
							joint_obs[node_i]->ob_to_world_matrix = ob->ob_to_world_matrix * ob->anim_node_data[node_i].node_hierarchical_to_object/*node_transform*/ * Matrix4f::uniformScaleMatrix(0.6f);//Matrix4f::translationMatrix(-0.5, 0, 0) * /*to_z_up * */Matrix4f::translationMatrix(node_transform.getColumn(3)) * Matrix4f::uniformScaleMatrix(0.02f);
							updateObjectTransformData(*joint_obs[node_i]);
						}
				}
			}
		}


		// Upload computed joint matrices to GPU
		if(use_ob_and_mat_data_gpu_resident)
		{
			for(size_t i=0; i<animated_obs_to_process.size(); ++i)
			{
				GLObject* ob = animated_obs_to_process[i];
				assert(ob->joint_matrices_base_index >= 0);
				assert(ob->joint_matrices_block);
				if(ob->joint_matrices_base_index >= 0)
					joint_matrices_ssbo->updateData(/*dest offset=*/sizeof(Matrix4f) * ob->joint_matrices_base_index, /*src data=*/ob->joint_matrices.data(), /*src size=*/ob->joint_matrices.dataSizeBytes());
				else
					conPrint("Error, ob->joint_matrices_base_index < 0");
			}
		}
	}

	this->last_num_animated_obs_processed = num_animated_obs_processed;
	anim_update_duration = anim_profile_timer.elapsed();


	if(global_sky_probe_needs_bake && probe_bake_from_cubemap_prog.nonNull() && cosine_env_tex.nonNull())
	{
		bakeGlobalSkyProbe();
		global_sky_probe_needs_bake = false;
	}

	// Before the main render: probe capture rebinds framebuffers and rewrites the shared uniform blocks, and the
	// blocks are written again below for this frame's camera.
	if(irradianceProbesEnabled())
		updateProbes();


	//================= Compute view (world space to camera space) matrix =================
	// Indigo/Substrata camera convention is z=up, y=forwards, x=right.
	// OpenGL is y=up, x=right, -z=forwards.
	const float e[16] = { 1, 0, 0, 0,	0, 0, -1, 0,	0, 1, 0, 0,		0, 0, 0, 1 };
	const Matrix4f indigo_to_opengl_cam_matrix = cur_scene->use_z_up ? Matrix4f(e) : Matrix4f::identity();

	const Matrix4f main_view_matrix = indigo_to_opengl_cam_matrix * cur_scene->world_to_camera_space_matrix;
	cur_scene->last_view_matrix = main_view_matrix;

	cur_scene->sun_dir_cam_space = main_view_matrix * cur_scene->sun_dir;

	//================= Update MaterialCommonUniforms, these values are constant for all materials for this frame. =================
	MaterialCommonUniforms common_uniforms;
	common_uniforms.frag_view_matrix = main_view_matrix;
	common_uniforms.sundir_cs = cur_scene->sun_dir_cam_space;
	common_uniforms.sundir_ws = cur_scene->sun_dir;
	common_uniforms.caustic_right_ws = causticRightWS(cur_scene->sun_dir);
	common_uniforms.caustic_up_ws = crossProduct(cur_scene->sun_dir, common_uniforms.caustic_right_ws);
	common_uniforms.sun_spec_rad_times_solid_angle = cur_scene->sun_spec_rad_times_solid_angle * 1.0e-9f;
	common_uniforms.sky_av_spec_rad         = cur_scene->sky_av_spec_rad        * 1.0e-9f;
	common_uniforms.sun_and_sky_av_spec_rad = cur_scene->sun_and_sky_av_spec_rad * 1.0e-9f;
	common_uniforms.air_scattering_coeffs = cur_scene->air_scattering_coeffs;
	common_uniforms.mat_common_campos_ws = campos_ws;
	common_uniforms.near_clip_dist = cur_scene->near_draw_dist;
	common_uniforms.far_clip_dist = cur_scene->max_draw_dist;
	common_uniforms.time = current_time;
	common_uniforms.l_over_w = cur_scene->lens_sensor_dist / cur_scene->use_sensor_width;
	common_uniforms.l_over_h = cur_scene->lens_sensor_dist / cur_scene->use_sensor_height;
	common_uniforms.w_over_l = cur_scene->use_sensor_width  / cur_scene->lens_sensor_dist;
	common_uniforms.h_over_l = cur_scene->use_sensor_height / cur_scene->lens_sensor_dist;
	common_uniforms.env_phi = cur_scene->sun_phi;
	common_uniforms.water_level_z = cur_scene->water_level_z;
	setWaterUniforms(common_uniforms, cur_scene->water_turbidity);
	common_uniforms.camera_type = (int)cur_scene->camera_type;
	common_uniforms.mat_common_flags = (cur_scene->cloud_shadows ? CLOUD_SHADOWS_FLAG : 0) | (settings.ssao ? DO_SSAO_FLAG : 0) | (use_probe_irradiance ? USE_PROBE_IRRADIANCE_FLAG : 0) | (use_probe_grid ? USE_PROBE_GRID_FLAG : 0) | (use_probe_visibility ? USE_PROBE_VISIBILITY_FLAG : 0) |
		(settings.msaa_samples >= 2 ? ALPHA_TO_COVERAGE_ENABLED_FLAG : 0) | (cur_scene->draw_water ? DRAW_WATER_FLAG : 0);
	common_uniforms.cloud_layer_mid_z = (cur_scene->cloud_settings.bottom_z + cur_scene->cloud_settings.top_z) * 0.5f;

	// Set from last frame's shadow map build for now, so we're not uploading uninitialised data.  The shadow maps
	// for this frame are rendered below, after which the current values are uploaded over the top.
	setShadowCascadeBiasScaleUniforms(common_uniforms, cur_scene->shadow_mapping.ptr());

	setProbeGridUniforms(common_uniforms);

	this->material_common_uniform_buf_ob->updateData(/*dest offset=*/0, &common_uniforms, sizeof(MaterialCommonUniforms));



	bindStandardTexturesToTextureUnits();

	endGPUSection(GPUSection_DataUpdates);

	if(draw_aurora && cur_scene->draw_aurora && (cur_scene->sun_dir[2] < 0.1))
		drawAuroraTex();

	// Must happen before the scene is drawn: water samples this while it is being rasterised, which is long
	// before doVolumetricCloudPass() runs.
	if(volumetricCloudsEnabled() && cloud_env_framebuffer.nonNull())
		drawCloudEnvMap();

	endGPUSection(GPUSection_AuroraAndCloudEnvMap);


	num_multi_draw_indirect_calls = 0;
	num_phong_uniform_buf_updates = 0;
	num_phong_uniform_buf_updates_skipped = 0;
	num_phong_texture_sets_bound = 0;
	num_phong_texture_sets_already_bound = 0;

	//=============== Render to shadow map depth buffer if needed ===============
	if(cur_scene->shadow_mapping)
	{
		renderToShadowMapDepthBuffer();

		// renderToShadowMapDepthBuffer() refits the cascade ortho volumes, which changes their bias scales, and it
		// runs after the material common uniforms were uploaded above.  Upload just those two fields again so the
		// biases match the shadow tex matrices the rest of the frame uses (those are read after this point, at the
		// shared vert uniforms update below).
		static_assert(offsetof(MaterialCommonUniforms, static_cascade_bias_scales) == offsetof(MaterialCommonUniforms, dynamic_cascade_bias_scales) + sizeof(Vec4f));
		setShadowCascadeBiasScaleUniforms(common_uniforms, cur_scene->shadow_mapping.ptr());
		this->material_common_uniform_buf_ob->updateData(/*dest offset=*/offsetof(MaterialCommonUniforms, dynamic_cascade_bias_scales),
			&common_uniforms.dynamic_cascade_bias_scales, sizeof(Vec4f) * 2);
	}


	bindStandardShadowMappingDepthTextures(); // Rebind now that the shadow maps have been redrawn, and hence cur_static_depth_tex has changed.

	endGPUSection(GPUSection_ShadowMaps);


#if EMSCRIPTEN
	// NOTE: EXT_color_buffer_half_float is included in WebGL 2: See https://emscripten.org/docs/optimizing/Optimizing-WebGL.html#optimizing-load-times-and-other-best-practices
	// However RGB16F is not supported as a render buffer format, just RGBA16F.  See https://developer.mozilla.org/en-US/docs/Web/API/WebGLRenderingContext/renderbufferStorage
	const OpenGLTextureFormat col_buffer_format = OpenGLTextureFormat::Format_RGBA_Linear_Half;
#else
	const OpenGLTextureFormat col_buffer_format = OpenGLTextureFormat::Format_RGB_Linear_Half;
#endif

	//=============== Allocate or reallocate buffers for drawing to ===============
	// We will render to renderbuffers (main_colour_renderbuffer, main_normal_renderbuffer) etc. attached to main_render_framebuffer.
	// We use renderbuffers as opposed to textures, as OpenGL ES 3.0 doesn't support multisample textures, whereas it does support multisample renderbuffers.
	// Also renderbuffers offer a bit more flexibility to the OpenGL implementation which could help with performance.
	//
	// To read the renderbuffers as textures, we will blit them to textures (main_colour_copy_texture etc..) using glBlitFramebuffer.
	// We will resolve the MSAA samples while doing this, so main_colour_copy_texture etc. are not MSAA textures.
	if(cur_scene->render_to_main_render_framebuffer)
	{
		const int xres = myMax(16, cur_scene->viewport_w);
		const int yres = myMax(16, cur_scene->viewport_h);
		const int msaa_samples = (settings.msaa_samples <= 1) ? -1 : settings.msaa_samples;

		bool main_texture_size_changed = false;

		// If buffer textures are the incorrect resolution, free them, we will allocate larger ones below.
		// Free any allocated textures first, to reduce max mem usage.
		if((cur_scene->main_colour_copy_texture &&
			(((int)cur_scene->main_colour_copy_texture->xRes() != xres) ||
			((int)cur_scene->main_colour_copy_texture->yRes() != yres)))
			||
			(cur_scene->main_colour_renderbuffer && (cur_scene->main_colour_renderbuffer->MSAASamples() != msaa_samples))
			)
		{
			// Free textures and render buffers before the framebuffers that they may be attached to.
			cur_scene->main_colour_copy_texture = NULL;
			cur_scene->main_normal_copy_texture = NULL;
			cur_scene->main_depth_copy_texture = NULL;
			cur_scene->transparent_accum_copy_texture = NULL;
			cur_scene->total_transmittance_copy_texture = NULL;
			cur_scene->splat_accum_copy_texture = NULL;

			cur_scene->main_colour_renderbuffer = NULL;
			cur_scene->main_normal_renderbuffer = NULL;
			cur_scene->main_depth_renderbuffer = NULL;
			cur_scene->transparent_accum_renderbuffer = NULL;
			cur_scene->total_transmittance_renderbuffer = NULL;
			cur_scene->splat_accum_renderbuffer = NULL; // Reallocated by drawSplatClouds() if the scene has splat clouds.

			cur_scene->main_render_framebuffer = NULL;
			cur_scene->main_render_copy_framebuffer = NULL;

			main_texture_size_changed = true;
		}

		if(cur_scene->main_colour_copy_texture.isNull())
		{
			const OpenGLTextureFormat normal_buffer_format = normal_texture_is_uint ? OpenGLTextureFormat::Format_RGBA_Integer_Uint8 : OpenGLTextureFormat::Format_RGBA_Linear_Uint8;

			conPrint("Allocating main render buffers and textures with width " + toString(xres) + " and height " + toString(yres));
			conPrint("MSAA samples " + toString(msaa_samples) + ", col buffer format: " + std::string(textureFormatString(col_buffer_format)));
			conPrint("normal buffer format: " + std::string(textureFormatString(normal_buffer_format)));

			cur_scene->main_colour_copy_texture = new OpenGLTexture(xres, yres, this,
				ArrayRef<uint8>(), // data
				col_buffer_format,
				OpenGLTexture::Filtering_Nearest,
				OpenGLTexture::Wrapping_Clamp,
				false, // has_mipmaps
				/*MSAA_samples=*/1
			);

			cur_scene->main_normal_copy_texture = new OpenGLTexture(xres, yres, this,
				ArrayRef<uint8>(), // data
				normal_buffer_format,
				OpenGLTexture::Filtering_Nearest,
				OpenGLTexture::Wrapping_Clamp,
				false, // has_mipmaps
				/*MSAA_samples=*/1
			);

			const OpenGLTextureFormat transparent_accum_format = col_buffer_format;
			const OpenGLTextureFormat total_transmittance_format = OpenGLTextureFormat::Format_RGBA_Linear_Half;

			if(use_order_indep_transparency)
			{
				cur_scene->transparent_accum_copy_texture = new OpenGLTexture(xres, yres, this,
					ArrayRef<uint8>(), // data
					transparent_accum_format,
					OpenGLTexture::Filtering_Nearest,
					OpenGLTexture::Wrapping_Clamp,
					false, // has_mipmaps
					/*MSAA_samples=*/1
				);

				cur_scene->total_transmittance_copy_texture = new OpenGLTexture(xres, yres, this,
					ArrayRef<uint8>(), // data
					total_transmittance_format,
					OpenGLTexture::Filtering_Nearest,
					OpenGLTexture::Wrapping_Clamp,
					false, // has_mipmaps
					/*MSAA_samples=*/1
				);
			}


			const OpenGLTextureFormat depth_format = OpenGLTextureFormat::Format_Depth_Float;

			cur_scene->main_depth_copy_texture = new OpenGLTexture(xres, yres, this,
				ArrayRef<uint8>(), // data
				depth_format,
				OpenGLTexture::Filtering_Nearest,
				OpenGLTexture::Wrapping_Clamp,
				false, // has_mipmaps
				/*MSAA_samples=*/1
			);


			if(texture_debug_preview_overlay_obs.size() >= 1)
				texture_debug_preview_overlay_obs[0]->material.albedo_texture = cur_scene->main_depth_copy_texture;

		
			// Allocate renderbuffers.  Note that these must have the same format as the textures, otherwise the glBlitFramebuffer copies will fail in WebGL.
			cur_scene->main_colour_renderbuffer = new RenderBuffer(xres, yres, msaa_samples, col_buffer_format);
			cur_scene->main_normal_renderbuffer = new RenderBuffer(xres, yres, msaa_samples, normal_buffer_format);
			cur_scene->main_depth_renderbuffer  = new RenderBuffer(xres, yres, msaa_samples, depth_format);
			if(use_order_indep_transparency)
			{
				cur_scene->transparent_accum_renderbuffer = new RenderBuffer(xres, yres, msaa_samples, transparent_accum_format);
				cur_scene->total_transmittance_renderbuffer  = new RenderBuffer(xres, yres, msaa_samples, total_transmittance_format);
			}

			cur_scene->main_render_framebuffer = new FrameBuffer();
			cur_scene->main_render_framebuffer->attachRenderBuffers(*cur_scene->main_colour_renderbuffer, GL_COLOR_ATTACHMENT0,
			                                                        *cur_scene->main_normal_renderbuffer, GL_COLOR_ATTACHMENT1,
			                                                        *cur_scene->main_depth_renderbuffer, GL_DEPTH_ATTACHMENT);
			assert(cur_scene->main_render_framebuffer->isComplete());


			cur_scene->main_render_copy_framebuffer = new FrameBuffer();
			cur_scene->main_render_copy_framebuffer->attachTextures(*cur_scene->main_colour_copy_texture, GL_COLOR_ATTACHMENT0,
			                                                        *cur_scene->main_normal_copy_texture, GL_COLOR_ATTACHMENT1,
			                                                        *cur_scene->main_depth_copy_texture, GL_DEPTH_ATTACHMENT);
			assert(cur_scene->main_render_copy_framebuffer->isComplete());


			// Only OIT compositing needs the pre-DOF colour buffer.
			if(use_order_indep_transparency)
			{
				cur_scene->pre_dof_colour_texture = new OpenGLTexture(xres, yres, this,
					ArrayRef<uint8>(), // data
					col_buffer_format,
					OpenGLTexture::Filtering_Nearest,
					OpenGLTexture::Wrapping_Clamp,
					false, // has_mipmaps
					/*MSAA_samples=*/1
				);
				cur_scene->pre_dof_framebuffer = new FrameBuffer();
				cur_scene->pre_dof_framebuffer->attachTexture(*cur_scene->pre_dof_colour_texture, GL_COLOR_ATTACHMENT0);
			}

			cur_scene->post_dof_colour_texture = new OpenGLTexture(xres, yres, this,
				ArrayRef<uint8>(), // data
				col_buffer_format,
				OpenGLTexture::Filtering_Nearest,
				OpenGLTexture::Wrapping_Clamp,
				false, // has_mipmaps
				/*MSAA_samples=*/1
			);
			cur_scene->post_dof_framebuffer = new FrameBuffer();
			cur_scene->post_dof_framebuffer->attachTexture(*cur_scene->post_dof_colour_texture, GL_COLOR_ATTACHMENT0);

			cur_scene->fog_colour_texture = new OpenGLTexture(xres, yres, this,
				ArrayRef<uint8>(), // data
				col_buffer_format,
				OpenGLTexture::Filtering_Nearest,
				OpenGLTexture::Wrapping_Clamp,
				false, // has_mipmaps
				/*MSAA_samples=*/1
			);
			cur_scene->fog_framebuffer = new FrameBuffer();
			cur_scene->fog_framebuffer->attachTexture(*cur_scene->fog_colour_texture, GL_COLOR_ATTACHMENT0);

			if(settings.volumetric_clouds_support)
			{
				// The raymarch runs at half resolution.  Round up, so that every full-res pixel has a half-res
				// pixel covering it; cloud_composite_frag_shader.glsl indexes the half-res buffer at px/2.
				const size_t cloud_xres = (xres + 1) / 2;
				const size_t cloud_yres = (yres + 1) / 2;

				// Needs an alpha channel for the transmittance, and float precision since the rgb is scene
				// radiance, not a displayable colour.
				cur_scene->cloud_texture = new OpenGLTexture(cloud_xres, cloud_yres, this,
					ArrayRef<uint8>(), // data
					OpenGLTextureFormat::Format_RGBA_Linear_Half,
					OpenGLTexture::Filtering_Nearest, // The composite pass does its own depth-aware filtering.
					OpenGLTexture::Wrapping_Clamp,
					false, // has_mipmaps
					/*MSAA_samples=*/1
				);
				cur_scene->cloud_framebuffer = new FrameBuffer();
				cur_scene->cloud_framebuffer->attachTexture(*cur_scene->cloud_texture, GL_COLOR_ATTACHMENT0);
			}


			bindStandardTexturesToTextureUnits(); // Rebind textures as we have a new main_colour_copy_texture etc. that needs to get rebound.
		}

		if(settings.ssao && (!cur_scene->ssao_texture || main_texture_size_changed))
		{
			cur_scene->createSSAOTextures(this, this->normal_texture_is_uint);
			bindStandardTexturesToTextureUnits(); // Rebind textures as we have a new main_colour_copy_texture etc. that needs to get rebound.
		}

		cur_scene->main_render_framebuffer->bindForDrawing();
	}
	else
	{
		// Bind requested target frame buffer as output buffer
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, this->target_frame_buffer.nonNull() ? this->target_frame_buffer->buffer_name : 0);
	}


	glViewport(0, 0, cur_scene->viewport_w, cur_scene->viewport_h); // Viewport may have been changed by shadow mapping.
	
#if !defined(OSX)
	if(use_reverse_z)
		glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
#endif
	
	glDepthFunc(use_reverse_z ? GL_GREATER : GL_LESS);

	if(cur_scene->render_to_main_render_framebuffer)
	{
		// Bind normal texture as the second colour target.  Need to do this here as transparent object render pass changes this binding.
		cur_scene->main_render_framebuffer->attachRenderBuffersAndBindForDrawing(
			*cur_scene->main_colour_renderbuffer, GL_COLOR_ATTACHMENT0, 
			*cur_scene->main_normal_renderbuffer, GL_COLOR_ATTACHMENT1
		);

		// Draw to all colour buffers: colour and normal buffer.
		cur_scene->main_render_framebuffer->setTwoDrawBuffers(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1);

		// Clear colour render buffer
		cur_scene->main_render_framebuffer->clearFloatColourBuffer(/*drawbuffer=*/0, cur_scene->background_colour, /*alpha=*/1.f);

		// Clear normal render buffer.  Note that we have to use the uint version for clearing the normal buffer if it's a uint format.
		if(normal_texture_is_uint)
			cur_scene->main_render_framebuffer->clearUIntColourBuffer(/*drawbuffer=*/1, /*r=*/0, 0, 0, 0);
		else
			cur_scene->main_render_framebuffer->clearFloatColourBuffer(/*drawbuffer=*/1, Colour3f(0.f), /*alpha=*/0.f);
	}
	else
	{
		// Clear colour render buffer
		FrameBuffer::clearCurrentlyBoundFloatColourBuffer(/*drawbuffer=*/0, cur_scene->background_colour, /*alpha=*/1.f);
	}

	// Clear depth buffer
	FrameBuffer::clearCurrentlyBoundDepthBuffer(/*depth=*/use_reverse_z ? 0.0f : 1.f); // For reversed-z, the 'far' z value is 0, instead of 1.
	
	glLineWidth(1);

	
	
	//================= Compute projection matrix from camera settings =================
	const double z_far  = cur_scene->max_draw_dist;  // Distance to far clipping plane
	const double z_near = cur_scene->near_draw_dist; // Distance to near clipping plane

	// The usual OpenGL projection matrix and w divide maps z values to [-1, 1] after the w divide.  See http://www.songho.ca/opengl/gl_projectionmatrix.html
	// Use a 'z-reversal matrix', to Change this mapping to [0, 1] while reversing values.  See https://dev.theomader.com/depth-precision/ for details.
	const Matrix4f reverse_z_matrix     = getReverseZMatrixOrIdentity();

	Matrix4f proj_matrix;
	if(cur_scene->camera_type == OpenGLScene::CameraType_Perspective)
	{
		const double w = 0.5 * cur_scene->use_sensor_width  / cur_scene->lens_sensor_dist; // Half width of camera view frustum at distance 1 from camera.
		const double h = 0.5 * cur_scene->use_sensor_height / cur_scene->lens_sensor_dist;

		const double unit_shift_up    = cur_scene->lens_shift_up_distance    / cur_scene->lens_sensor_dist;
		const double unit_shift_right = cur_scene->lens_shift_right_distance / cur_scene->lens_sensor_dist;

		const double x_min = z_near * (-w + unit_shift_right);
		const double x_max = z_near * ( w + unit_shift_right);
		const double y_min = z_near * (-h + unit_shift_up);
		const double y_max = z_near * ( h + unit_shift_up);

		const Matrix4f raw_proj_matrix     = infiniteFrustumMatrix(x_min, x_max, y_min, y_max, z_near);
		if(use_reverse_z)
		{
			proj_matrix = reverse_z_matrix * raw_proj_matrix;
#ifndef NDEBUG
			{
				Vec4f test_v = raw_proj_matrix * Vec4f(0, 0, -(float)z_near, 1.f);
				assert(epsEqual(test_v, Vec4f(0, 0, -(float)z_near, (float)z_near)));// Gets mapped to -1 after w_c divide.
			}
			{
				Vec4f test_v = proj_matrix * Vec4f(0, 0, -(float)z_near, 1.f);
				assert(epsEqual(test_v, Vec4f(0, 0, (float)z_near, (float)z_near))); // Gets mapped to +1 after w_c divide.
			}
#endif
			/*{
				const float far_dist = 1.0e6f;
				Vec4f test_v = raw_proj_matrix * Vec4f(0, 0, -far_dist, 1.f);
				const float ndc_z = test_v[2] / test_v[3];
				assert(epsEqual(ndc_z, 1.f));// Gets mapped to +1 after w divide.
				//assert(approxEq(test_v, Vec4f(0, 0, far_dist, far_dist)));// Gets mapped to +1 after w divide.
			}
			{
				const float far_dist = 1.0e6f;
				Vec4f test_v = proj_matrix * Vec4f(0, 0, -far_dist, 1.f);
				const float ndc_z = test_v[2] / test_v[3];
				assert(epsEqual(ndc_z, 0.f));// Gets mapped to +1 after w divide.

				//assert(approxEq(test_v, Vec4f(0, 0, 0, far_dist)));// Gets mapped to 0 after w divide.
			}*/
		}
		else
			proj_matrix = raw_proj_matrix;
	}
	else if(cur_scene->camera_type == OpenGLScene::CameraType_Orthographic || cur_scene->camera_type == OpenGLScene::CameraType_DiagonalOrthographic)
	{
		const double w = 0.5 * cur_scene->use_sensor_width; // Half width of camera view frustum at distance 1 from camera.
		const double h = 0.5 * cur_scene->use_sensor_height;

		if(cur_scene->camera_type == OpenGLScene::CameraType_Orthographic)
		{
			proj_matrix = reverse_z_matrix * orthoMatrix(
				-w, // left
				w, // right
				-h, // bottom
				h, // top
				z_near,
				z_far
			);
		}
		else
		{
			const float cam_z = cur_scene->cam_to_world.getColumn(3)[2];
			
			proj_matrix = reverse_z_matrix * diagonalOrthoMatrix(
				-w, // left
				w, // right
				-h, // bottom
				h, // top
				z_near,
				z_far,
				cam_z
			);
		}
	}
	else if(cur_scene->camera_type == OpenGLScene::CameraType_Identity)
	{
		proj_matrix = Matrix4f::identity();
	}

	const Matrix4f view_matrix = main_view_matrix;

#if !defined(EMSCRIPTEN)
	// Draw solid polygons
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
#endif

	
	//================= Update shared vert uniforms buffer =================
	{
		SharedVertUniforms uniforms;
		uniforms.proj_matrix = proj_matrix;
		uniforms.view_matrix = view_matrix;
		uniforms.campos_ws = cur_scene->cam_to_world.getColumn(3);
		uniforms.vert_sundir_ws = cur_scene->sun_dir;
		uniforms.grass_pusher_sphere_pos = cur_scene->grass_pusher_sphere_pos;
		uniforms.vert_uniforms_time = current_time;
		uniforms.wind_strength = cur_scene->wind_strength;

		this->shared_vert_uniform_buf_ob->updateData(/*dest offset=*/0, &uniforms, sizeof(SharedVertUniforms));

		// Set shadow_texture_matrix in MaterialCommonUniforms
		if(cur_scene->shadow_mapping)
		{
			// The first matrices in our packed array are the dynamic tex matrices
			for(int i = 0; i < ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES; ++i)
				common_uniforms.frag_shadow_texture_matrix[i] = cur_scene->shadow_mapping->dynamic_tex_matrix[i];

			// Following those are the static tex matrices.  Use cur_static_depth_tex to select the current (complete) depth tex.
			for(int i = 0; i < ShadowMapping::NUM_STATIC_DEPTH_TEXTURES; ++i)
				common_uniforms.frag_shadow_texture_matrix[ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES + i] = cur_scene->shadow_mapping->static_tex_matrix[cur_scene->shadow_mapping->cur_static_depth_tex * ShadowMapping::NUM_STATIC_DEPTH_TEXTURES + i];
		}
		else
			for(int i = 0; i < ShadowMapping::NUM_DYNAMIC_DEPTH_TEXTURES + ShadowMapping::NUM_STATIC_DEPTH_TEXTURES; ++i)
				common_uniforms.frag_shadow_texture_matrix[i] = Matrix4f::identity();

		this->material_common_uniform_buf_ob->updateData(/*dest offset=*/0, &common_uniforms, sizeof(MaterialCommonUniforms));
	}


	// Each pass:
	// * binds the framebuffer the pass will draw to.
	// * Sets the buffers it will draw to, with e.g. setSingleDrawBuffer or setTwoDrawBuffers.
	// * Preserves the standard render buffer attachment bindings for main_render_framebuffer: 0 = colour, 1 = normal, also the depth attachment binding.
	// * Preserves the standard texture attachment bindings for main_render_copy_framebuffer: 0 = colour, 1 = normal, also the depth attachment binding.
	// * preserves viewport as (0, 0, viewport_w, viewport_h)
	endGPUSection(GPUSection_FramebufferSetup);

	main_depth_copy_up_to_date = false;

	//================= Generate outline texture =================
	generateOutlineTexture(view_matrix, proj_matrix);

	if(settings.ssao)
	{
		// Disable reading from SSAO output texture (DO_SSAO_FLAG) for the prepass, set DOING_SSAO_PREPASS_FLAG.  Also disable ALPHA_TO_COVERAGE_ENABLED_FLAG since we are drawing to a MSAA samples=1 buffer.
		const int old_flags = common_uniforms.mat_common_flags;
		common_uniforms.mat_common_flags = BitUtils::getWithBitZeroed(common_uniforms.mat_common_flags, DO_SSAO_FLAG | ALPHA_TO_COVERAGE_ENABLED_FLAG) | DOING_SSAO_PREPASS_FLAG;
		this->material_common_uniform_buf_ob->updateData(/*dest offset=*/0, &common_uniforms, sizeof(MaterialCommonUniforms));

		// drawDepthPrePass(view_matrix, proj_matrix);
		drawColourAndDepthPrePass(view_matrix, proj_matrix);

		computeSSAO(proj_matrix);

		// Restore flags
		common_uniforms.mat_common_flags = old_flags;
		this->material_common_uniform_buf_ob->updateData(/*dest offset=*/0, &common_uniforms, sizeof(MaterialCommonUniforms));
	}
	endGPUSection(GPUSection_PrePassAndSSAO);

	//================= Draw non-transparent (opaque) batches from objects =================
	drawNonTransparentMaterialBatches(view_matrix, proj_matrix);

	//================= Draw alpha punch-through objects =================
	// These are excluded from the batches above so that they are drawn after the alpha-tested materials.  Has to stay here, with
	// the opaque geometry, so their depth is in the buffer before the passes below read it.
	drawAlphaPunchThroughObjects(view_matrix, proj_matrix);

	if(draw_probe_debug_spheres && irradianceProbesEnabled())
		drawProbeDebugSpheres(view_matrix, proj_matrix);

	//================= Draw background env map =================
	// Drawn after opaque and alpha punch-through geometry with depth set to the far plane so Early-Z skips occluded pixels.
	drawBackgroundEnvMap(view_matrix, proj_matrix);
	endGPUSection(GPUSection_BackgroundEnvMap); // Here rather than in drawBackgroundEnvMap(), as that is also called for probe captures.

	//================= Draw water objects =================
	drawWaterObjects(view_matrix, proj_matrix);

	//================= Draw decals =================
	drawDecals(view_matrix, proj_matrix);

	//================= Draw volumetric clouds =================
	// The clouds are blended over the scene up to the depth in the depth buffer, so this comes after everything that writes depth, and before
	// the splat clouds, alpha-blended objects, particles and transparent objects, which don't, so that those are drawn over the clouds.
	if(cur_scene->render_to_main_render_framebuffer && volumetricCloudsEnabled() && cur_scene->cloud_framebuffer.nonNull())
		doVolumetricCloudPass();

	//================= Draw Gaussian splat clouds =================
	// Before the alpha-blended objects, so that transparent props composite over splat captures, which are environment content.
	drawSplatClouds(view_matrix, proj_matrix);

	//================= Draw triangle batches with that use alpha-blending (e.g. participating media materials / particles, text objects) =================
	drawAlphaBlendedObjects(view_matrix, proj_matrix);

	//================= Draw particles =================
	// After the alpha-blended objects: particles are additive, so they don't need to be ordered against each other, but
	// they do need to go on top of whatever was blended into the colour buffer before them.
	drawParticles(view_matrix, proj_matrix);

	//================= Draw triangle batches with transparent materials =================
	drawTransparentMaterialBatches(view_matrix, proj_matrix);

	//================= Draw always-visible objects =================
	drawAlwaysVisibleObjects(view_matrix, proj_matrix);
	
	//================= Draw outlines around selected objects =================
	drawOutlinesAroundSelectedObjects();

	if(cur_scene->render_to_main_render_framebuffer)
	{
		ZoneScopedN("Post process"); // Tracy profiler
		TracyGpuZone("Post process");

		// We have rendered to main_render_framebuffer / main_colour_texture / main_normal_texture / main_depth_texture.

		//================================= Do post processes: bloom effect =================================

		// Generate downsized image
		/*
		This is the computation graph for computing downsized and blurred buffers:

		---------------> full buffer -------------> downsize_framebuffers[0] ------------> blur_framebuffers_x[0] -----------> blur_framebuffers[0]
		 render scene                 downsize            |                     blur x                              blur y       
		                                                  |
		                                                  |--------------> downsize_framebuffers[1] -------> blur_framebuffers_x[1] ------------>  blur_framebuffers[1]
		                                                       downsize               |             blur x                             blur y
		                                                                              |
		                                                                              -----------> downsize_framebuffers[2] -----------> blur_framebuffers_x[2] ------------>  blur_framebuffers[2]
		                                                                                  downsize              |             blur x                             blur y
		
		All blurred low res buffers are then read from and added to the resulting buffer.
		*/
		const int use_main_viewport_w = myMax(16, cur_scene->viewport_w);
		const int use_main_viewport_h = myMax(16, cur_scene->viewport_h);

		const int expected_downsize_0_w = Maths::roundedUpDivide(use_main_viewport_w, 2);
		const int expected_downsize_0_h = Maths::roundedUpDivide(use_main_viewport_h, 2);

		if(cur_scene->downsize_target_textures.empty() ||
			((int)cur_scene->downsize_framebuffers[0]->xRes() != expected_downsize_0_w || (int)cur_scene->downsize_framebuffers[0]->yRes() != expected_downsize_0_h)
			)
		{
			conPrint("(Re)Allocing downsize_framebuffers etc..");

			// Use main viewport w + h for this.  This is because we don't want to keep reallocating these textures for random setViewport calls.
			//assert(main_viewport_w > 0);
			int w = use_main_viewport_w;
			int h = use_main_viewport_h;

			cur_scene->downsize_target_textures.resize(NUM_BLUR_DOWNSIZES);
			cur_scene->downsize_framebuffers   .resize(NUM_BLUR_DOWNSIZES);
			cur_scene->blur_target_textures_x  .resize(NUM_BLUR_DOWNSIZES);
			cur_scene->blur_framebuffers_x     .resize(NUM_BLUR_DOWNSIZES);
			cur_scene->blur_target_textures    .resize(NUM_BLUR_DOWNSIZES);
			cur_scene->blur_framebuffers       .resize(NUM_BLUR_DOWNSIZES);

			// Free any allocated textures first, to reduce max mem usage.
			for(int i=0; i<NUM_BLUR_DOWNSIZES; ++i)
			{
				cur_scene->downsize_target_textures[i] = NULL;
				cur_scene->blur_target_textures_x[i] = NULL;
				cur_scene->blur_target_textures[i] = NULL;

				cur_scene->downsize_framebuffers[i] = NULL;
				cur_scene->blur_framebuffers_x[i] = NULL;
				cur_scene->blur_framebuffers[i] = NULL;
			}

			glDepthMask(GL_FALSE); // Disable writing to depth buffer.  Do this before checking for framebuffer completeness below.

#if EMSCRIPTEN
			// Suppress 'drawElementsInstanced: Tex image TEXTURE_2D level 0 is incurring lazy initialization.' WebGL warning by passing some initial texture data.
			js::Vector<uint8, 16> temp_data(Maths::roundedUpDivide(w, 2) * Maths::roundedUpDivide(h, 2) * /*num components=*/4 * /*sizeof half float=*/2);
			ArrayRef<uint8> initial_data_ref(temp_data);
#else
			ArrayRef<uint8> initial_data_ref(NULL, 0);
#endif

			for(int i=0; i<NUM_BLUR_DOWNSIZES; ++i)
			{
				w = Maths::roundedUpDivide(w, 2);
				h = Maths::roundedUpDivide(h, 2);
				assert(w >= 1 && h >= 1);

				if(i == 0)
				{
					assert(w == expected_downsize_0_w);
					assert(h == expected_downsize_0_h);
				}

				// conPrint("Allocing downsize_target_textures with dims " + toString(w) + " x " + toString(h));

				// Clamp texture reads otherwise edge outlines will wrap around to other side of frame.
				cur_scene->downsize_target_textures[i] = new OpenGLTexture(w, h, this, ArrayRef<uint8>(), col_buffer_format, OpenGLTexture::Filtering_Bilinear, OpenGLTexture::Wrapping_Clamp);
				cur_scene->downsize_framebuffers[i] = new FrameBuffer();
				cur_scene->downsize_framebuffers[i]->attachTexture(*cur_scene->downsize_target_textures[i], GL_COLOR_ATTACHMENT0);

				if(!cur_scene->downsize_framebuffers[i]->isComplete())
				{
					conPrint("Error: downsize_framebuffers: framebuffer is not complete.");
					assert(0);
				}


				cur_scene->blur_target_textures_x[i] = new OpenGLTexture(w, h, this, ArrayRef<uint8>(), col_buffer_format, OpenGLTexture::Filtering_Bilinear, OpenGLTexture::Wrapping_Clamp);
				cur_scene->blur_framebuffers_x[i] = new FrameBuffer();
				cur_scene->blur_framebuffers_x[i]->attachTexture(*cur_scene->blur_target_textures_x[i], GL_COLOR_ATTACHMENT0);

				// Use bilinear, this tex is read from and accumulated into final buffer.
				cur_scene->blur_target_textures[i] = new OpenGLTexture(w, h, this, initial_data_ref, col_buffer_format, OpenGLTexture::Filtering_Bilinear, OpenGLTexture::Wrapping_Clamp);
				cur_scene->blur_framebuffers[i] = new FrameBuffer();
				cur_scene->blur_framebuffers[i]->attachTexture(*cur_scene->blur_target_textures[i], GL_COLOR_ATTACHMENT0);
			}

			// TEMP: Show downsize texture debug output
			if(false)
			{
				// Remove old preview obs, if any
				for(size_t i=0; i<texture_debug_preview_overlay_obs.size(); ++i)
					removeOverlayObject(texture_debug_preview_overlay_obs[i]);
				texture_debug_preview_overlay_obs.clear();

				int x=0;
				int y=0;
				for(size_t i=0; i<cur_scene->downsize_target_textures.size(); ++i)
				{
					OverlayObjectRef texture_debug_preview_overlay_ob =  new OverlayObject();
					texture_debug_preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-1.f + x*0.5f, 0.5f - y*0.5f, 0) * Matrix4f::uniformScaleMatrix(0.5f);
					texture_debug_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
					texture_debug_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
					texture_debug_preview_overlay_ob->material.albedo_texture = cur_scene->downsize_target_textures[i];

					texture_debug_preview_overlay_obs.push_back(texture_debug_preview_overlay_ob);

					addOverlayObject(texture_debug_preview_overlay_ob);

					x++;
					if(x >= 4)
					{
						y++;
						x = 0;
					}
				}
			}
		}


		const bool do_DOF_blur = cur_scene->dof_blur_strength > 0;
		const bool do_fog      = (cur_scene->fog_settings.layer_0_A > 0) || (cur_scene->fog_settings.layer_1_A > 0);

		// Copy from renderbuffer to our framebuffer copy with textures bound (main_render_copy_framebuffer), so we can access the main buffer as a colour texture.
		const bool need_depth_copy = (do_DOF_blur || do_fog) && !main_depth_copy_up_to_date;
		blitFrameBuffer(/*src_framebuffer=*/*cur_scene->main_render_framebuffer, /*dest_framebuffer=*/*cur_scene->main_render_copy_framebuffer,
			/*num_buffers_to_copy=*/1, /*copy_buf0_colour=*/true, /*copy_buf0_depth=*/need_depth_copy); // We need the depth buffer when doing DOF blur or fog.
		if(need_depth_copy)
			main_depth_copy_up_to_date = true;

		/*
		This is the case where we do both order-independent transparency (OIT) and DOF blur:

		main_render_copy_framebuffer (main_colour_copy_texture, main_depth_copy_texture, ...)
		  |
		   OIT compositing (OIT_composite_prog)
		  |
		  v
		pre_dof_framebuffer (pre_dof_colour_texture)
		  |
		    DOF bokeh blur (dof_blur_prog)
		  |
		  v
		post_dof_framebuffer (post_dof_colour_texture)
		  |       |
		  |       bloom downsample and blur (downsize_prog, gaussian_blur_prog)
		  |       |
		  |       v
		  |     blur_framebuffers
		   \      |
		    \     |
		      \   |
		       v  v
		        final imaging (final_imaging_prog)
		        |
		        v
		target_frame_buffer
		*/

		endGPUSection(GPUSection_DownsizeSetup);

		//================= Do order-independent transparency compositing =================
		OpenGLTexture* current_colour_tex_input = cur_scene->main_colour_copy_texture.ptr();
		if(use_order_indep_transparency)
		{
			doOITCompositing();

			current_colour_tex_input = cur_scene->pre_dof_colour_texture.ptr(); // doOITCompositing writes to pre_dof_colour_texture
		}

		//================= Do fog post-process =================
		if(do_fog)
		{
			doFogPostProcess(current_colour_tex_input, view_matrix, proj_matrix);

			current_colour_tex_input = cur_scene->fog_colour_texture.ptr(); // doFogPostProcess() writes to fog_colour_texture
		}

		//================= Do DOF blur =================
		if(do_DOF_blur)
		{
			doDOFBlur(current_colour_tex_input);

			current_colour_tex_input = cur_scene->post_dof_colour_texture.ptr(); // doDOFBlur() writes to post_dof_colour_texture
		}

		//================= Do postprocess bloom =================
		doBloomPostProcess(current_colour_tex_input);
		
		//================= Do final imaging =================
		// Final imaging is order-independent transparency compositing, adding together bloom results, and doing tonemapping.
		// See final_imaging_frag_shader.glsl
		doFinalImaging(current_colour_tex_input);

	} // End if(cur_scene->render_to_main_render_framebuffer)


	//================= Start frame grab, if requested =================
	// Before the UI overlay objects are drawn, so they aren't included in the grabbed frame.
	if(frame_grabber)
	{
		try
		{
			frame_grabber->startFrameGrab(/*src framebuffer=*/target_frame_buffer ? target_frame_buffer->buffer_name : 0, cur_scene->viewport_w, cur_scene->viewport_h,
				frame_grab_dest_w, frame_grab_dest_h, frame_grab_time);
		}
		catch(glare::Exception& e)
		{
			conPrint("Error while starting frame grab: " + e.what());
		}
		frame_grabber = nullptr;
	}


	//================= Draw UI overlay objects =================
	// We will do this after the final imaging shader runs above, so that the UI is drawn over transparent objects.
	if(cur_scene->draw_overlay_objects)
		drawUIOverlayObjects(reverse_z_matrix);


	VAO::unbind(); // Unbind any bound VAO, so that its vertex and index buffers don't get accidentally overridden.
	current_bound_VAO = NULL;
	glActiveTexture(GL_TEXTURE0); // Make sure we don't overwrite a texture binding to a non-zero texture unit (tex unit zero is the scratch texture unit), while loading data into textures or creating new textures, outside of this draw() call.

	endGPUSection(GPUSection_UIOverlays); // The last section: also records any sections skipped this frame.

	if(query_profiling_enabled && cur_scene->collect_stats)
	{
#if EMSCRIPTEN
		buffered_total_timer->recordEnd();
#else
		end_query->recordTimestamp();
#endif
	}

	if(query_profiling_enabled && cur_scene->collect_stats)
	{
#if EMSCRIPTEN
		last_total_draw_GPU_time = buffered_total_timer->getLastTimeElapsed();
#else
		last_total_draw_GPU_time = end_query->getLastTimestamp() - start_query->getLastTimestamp();

		double section_begin_time = start_query->getLastTimestamp();
		for(int i=0; i<NUM_GPU_SECTIONS; ++i)
		{
			const double section_end_time = gpu_section_end_queries[i]->getLastTimestamp();
			last_gpu_section_times[i] = section_end_time - section_begin_time;
			section_begin_time = section_end_time;
		}
#endif

		dynamic_depth_draw_gpu_timer->checkResultAndStore();
		static_depth_draw_gpu_timer->checkResultAndStore();
		draw_opaque_obs_gpu_timer->checkResultAndStore();
		col_and_depth_pre_pass_gpu_timer->checkResultAndStore();
		compute_ssao_gpu_timer->checkResultAndStore();
		blur_ssao_gpu_timer->checkResultAndStore();
		decal_copy_buffers_timer->checkResultAndStore();
		draw_overlays_gpu_timer->checkResultAndStore();
		bloom_gpu_timer->checkResultAndStore();
		final_imaging_gpu_timer->checkResultAndStore();
		fog_post_process_gpu_timer->checkResultAndStore();
		draw_water_gpu_timer->checkResultAndStore();
	}

	if(cur_scene->collect_stats)
	{
		last_draw_CPU_time = draw_method_timer.elapsed();
		last_anim_update_duration = anim_update_duration;

		num_frames_since_fps_timer_reset++;
		if(fps_display_timer.elapsed() > 1.0)
		{
			last_fps = num_frames_since_fps_timer_reset / fps_display_timer.elapsed();
			num_frames_since_fps_timer_reset = 0;
			fps_display_timer.reset();
		}
	}

	add_debug_obs = false;


	// DEBUG: print out texture values
	if(0)//compute_ssao_texture)
	{
		// assert(ssao_texture->getFormat() == OpenGLTextureFormat::Format_RGBA_Linear_Half);
		// ImageMap<half, HalfComponentValueTraits> image_map(ssao_texture->xRes(), ssao_texture->yRes(), 4);
		// ssao_texture->readBackTexture(/*mipmap level=*/0, ArrayRef<uint8>((uint8*)image_map.getData(), image_map.getDataSizeB()));
		// 
		// conPrint("SSAO tex centre val: " + 
		// 	doubleToStringNDecimalPlaces(image_map.getPixel(image_map.getWidth()/2, image_map.getHeight()/2)[0], 3) + ", " +
		// 	doubleToStringNDecimalPlaces(image_map.getPixel(image_map.getWidth()/2, image_map.getHeight()/2)[1], 3) + ", " +
		// 	doubleToStringNDecimalPlaces(image_map.getPixel(image_map.getWidth()/2, image_map.getHeight()/2)[2], 3) + ", " +
		// 	doubleToStringNDecimalPlaces(image_map.getPixel(image_map.getWidth()/2, image_map.getHeight()/2)[3], 3)
		// );
	}

	//PerformanceAPI_EndEvent();
}


inline static void setFaceCulling(uint32 culling_bits)
{
	if(culling_bits != 0)
	{
		assert((culling_bits == SHIFTED_CULL_BACKFACE_BITS) || (culling_bits == SHIFTED_CULL_FRONTFACE_BITS));

		glEnable(GL_CULL_FACE);
		glCullFace((culling_bits == SHIFTED_CULL_BACKFACE_BITS) ? GL_BACK : GL_FRONT);
	}
	else
		glDisable(GL_CULL_FACE);
}


[[maybe_unused]] inline static std::string faceCullingBitsDescrip(uint32 culling_bits)
{
	if(culling_bits != 0)
	{
		assert((culling_bits == SHIFTED_CULL_BACKFACE_BITS) || (culling_bits == SHIFTED_CULL_FRONTFACE_BITS));
		return (culling_bits == SHIFTED_CULL_BACKFACE_BITS) ? "GL_BACK" : "GL_FRONT";
	}
	else
		return "No culling";
}


// Input: main_colour_copy_texture, transparent_accum_copy_texture, total_transmittance_copy_texture
// Output: pre_dof_framebuffer (pre_dof_colour_texture)
void OpenGLEngine::doOITCompositing()
{
	assert(use_order_indep_transparency);

	DebugGroup debug_group("doOITCompositing()");
	TracyGpuZone("doOITCompositing");

	//----------------------------- Setup -----------------------------
	glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.
	glDisable(GL_DEPTH_TEST); // Don't depth test

	current_scene->pre_dof_framebuffer->bindForDrawing();
	OIT_composite_prog->useProgram();
	bindMeshData(*unit_quad_meshdata);

	// Bind main_colour_texture as albedo_texture with texture unit 0
	bindTextureUnitToSampler(*current_scene->main_colour_copy_texture, /*texture_unit_index=*/0, /*sampler_uniform_location=*/OIT_composite_prog->albedo_texture_loc);

	// Bind transparent_accum_texture as texture_2 with texture unit 1
	bindTextureUnitToSampler(*current_scene->transparent_accum_copy_texture, /*texture_unit_index=*/1, /*sampler_uniform_location=*/OIT_composite_prog->user_uniform_info[OIT_COMPOSITE_TRANSPARENT_ACCUM_TEX_UNIFORM_INDEX].loc);

	// Bind total_transmittance_texture as texture_2 with texture unit 2
	bindTextureUnitToSampler(*current_scene->total_transmittance_copy_texture, /*texture_unit_index=*/2, /*sampler_uniform_location=*/OIT_composite_prog->user_uniform_info[OIT_COMPOSITE_TOTAL_TRANSMITTANCE_TEX_UNIFORM_INDEX].loc);

	//----------------------------- Draw the quad -----------------------------
	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);

	//----------------------------- Cleanup -----------------------------
	OpenGLProgram::useNoPrograms();

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE); // Restore writing to z-buffer.

	// Unbind textures from texture units.  Otherwise we get errors in Chrome: "GL_INVALID_OPERATION: Feedback loop formed between Framebuffer and active Texture."
	unbindTextureFromTextureUnit(*current_scene->main_colour_copy_texture, /*texture_unit_index=*/0);
	if(use_order_indep_transparency)
	{
		unbindTextureFromTextureUnit(*current_scene->transparent_accum_copy_texture, /*texture_unit_index=*/1);
		unbindTextureFromTextureUnit(*current_scene->total_transmittance_copy_texture, /*texture_unit_index=*/2);
	}

	endGPUSection(GPUSection_OITCompositing);
}


// Input: colour_tex_input
// Output: post_dof_framebuffer (post_dof_colour_texture)
void OpenGLEngine::doDOFBlur(OpenGLTexture* colour_tex_input)
{
	DebugGroup debug_group("doDOFBlur()");
	TracyGpuZone("doDOFBlur");

	//----------------------------- Setup -----------------------------
	glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.
	glDisable(GL_DEPTH_TEST); // Don't depth test

	current_scene->post_dof_framebuffer->bindForDrawing();
	dof_blur_prog->useProgram();
	bindMeshData(*unit_quad_meshdata);

	bindTextureUnitToSampler(*colour_tex_input,                       /*texture_unit_index=*/0, /*sampler_uniform_location=*/dof_blur_prog->albedo_texture_loc);
	bindTextureUnitToSampler(*current_scene->main_depth_copy_texture, /*texture_unit_index=*/1, /*sampler_uniform_location=*/dof_blur_depth_tex_location);

	glUniform1f(dof_blur_strength_location,       current_scene->dof_blur_strength);
	glUniform1f(dof_blur_focus_distance_location, current_scene->dof_blur_focus_distance);

	//----------------------------- Draw the quad -----------------------------
	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);

	//----------------------------- Cleanup -----------------------------
	OpenGLProgram::useNoPrograms();

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE); // Restore writing to z-buffer.

	// Unbind textures from texture units.  Otherwise we get errors in Chrome: "GL_INVALID_OPERATION: Feedback loop formed between Framebuffer and active Texture."
	unbindTextureFromTextureUnit(*colour_tex_input,                       /*texture_unit_index=*/0);
	unbindTextureFromTextureUnit(*current_scene->main_depth_copy_texture, /*texture_unit_index=*/1);

	endGPUSection(GPUSection_DOFBlur);
}


// Input: colour_tex_input
// Output: fog_colour_texture
void OpenGLEngine::doFogPostProcess(OpenGLTexture* colour_tex_input, const Matrix4f& /*view_matrix*/, const Matrix4f& /*proj_matrix*/)
{
	DebugGroup debug_group("doFogPostProcess()");
	TracyGpuZone("doFogPostProcess");

	if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && fog_post_process_gpu_timer->isIdle())
		fog_post_process_gpu_timer->beginTimerQuery();

	//----------------------------- Setup -----------------------------
	// Update fog_settings uniform buffer.
	FogGPUSettings fog_settings;
	fog_settings.layer_0_A = current_scene->fog_settings.layer_0_A;
	fog_settings.layer_0_B = current_scene->fog_settings.layer_0_B;
	fog_settings.layer_1_A = current_scene->fog_settings.layer_1_A;
	fog_settings.layer_1_B = current_scene->fog_settings.layer_1_B;
	this->fog_settings_uniform_buf_ob->updateData(/*dest offset=*/0, &fog_settings, sizeof(FogGPUSettings));


	glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.
	glDisable(GL_DEPTH_TEST); // Don't depth test.

	current_scene->fog_framebuffer->bindForDrawing();
	fog_post_prog->useProgram();
	bindMeshData(*unit_quad_meshdata);

	// Rebind some textures to texture units in case some other pass overwrote them.
	bindStandardShadowMappingDepthTextures();
	bindTextureToTextureUnit(*this->blue_noise_tex,                   /*texture_unit_index=*/BLUE_NOISE_TEXTURE_UNIT_INDEX);

	bindTextureUnitToSampler(*colour_tex_input,                       /*texture_unit_index=*/MAIN_COLOUR_COPY_TEXTURE_UNIT_INDEX, fog_post_prog->albedo_texture_loc);
	bindTextureUnitToSampler(*current_scene->main_depth_copy_texture, /*texture_unit_index=*/MAIN_DEPTH_COPY_TEXTURE_UNIT_INDEX,  fog_post_depth_tex_loc);

	//----------------------------- Draw the quad -----------------------------
	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);

	//----------------------------- Cleanup -----------------------------
	OpenGLProgram::useNoPrograms();

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);

	// Unbind textures from texture units to avoid feedback-loop errors.
	unbindTextureFromTextureUnit(*colour_tex_input,                       /*texture_unit_index=*/MAIN_COLOUR_COPY_TEXTURE_UNIT_INDEX);
	unbindTextureFromTextureUnit(*current_scene->main_depth_copy_texture, /*texture_unit_index=*/MAIN_DEPTH_COPY_TEXTURE_UNIT_INDEX);

	if(query_profiling_enabled && fog_post_process_gpu_timer->isRunning())
		fog_post_process_gpu_timer->endTimerQuery();

	endGPUSection(GPUSection_Fog);
}


// Raymarches the clouds into cloud_env_texture, a lat-long map indexed by world-space direction, which
// reflective materials read through sampleCloudEnvMap() in frag_utils.glsl.
// The raymarch is expensive and the clouds change slowly, so only one band of rows of the map is redrawn each frame, cycling
// through the bands, so each texel is refreshed every NUM_BANDS frames.  The whole map is drawn the first time.
void OpenGLEngine::drawCloudEnvMap()
{
	DebugGroup debug_group("drawCloudEnvMap()");
	TracyGpuZone("drawCloudEnvMap");

	this->cloud_settings_uniform_buf_ob->updateData(/*dest offset=*/0, &current_scene->cloud_settings, sizeof(CloudGPUSettings));

	glDepthMask(GL_FALSE);
	glDisable(GL_DEPTH_TEST);

	// bindStandardTexturesToTextureUnits() leaves this bound to a texture unit for the materials that read it.
	// Rendering to it while it is still bound is a feedback loop, which Chrome rejects outright.
	unbindTextureFromTextureUnit(*this->cloud_env_texture, /*texture_unit_index=*/CLOUD_ENV_TEXTURE_UNIT_INDEX);

	cloud_env_framebuffer->bindForDrawing();
	glViewport(0, 0, (int)cloud_env_texture->xRes(), (int)cloud_env_texture->yRes());

	cloud_env_prog->useProgram();
	bindMeshData(*unit_quad_meshdata);

	bindTextureToTextureUnit(*this->blue_noise_tex, /*texture_unit_index=*/BLUE_NOISE_TEXTURE_UNIT_INDEX);
	bindTextureToTextureUnit(*this->fbm_tex,        /*texture_unit_index=*/FBM_TEXTURE_UNIT_INDEX);

	glUniform1i(cloud_env_debug_pattern_loc, cloud_env_debug_pattern);

	bindTextureUnitToSampler(*this->cloud_shape_tex,  /*texture_unit_index=*/CLOUD_SHAPE_TEXTURE_UNIT_INDEX,  cloud_env_shape_tex_loc);
	bindTextureUnitToSampler(*this->cloud_detail_tex, /*texture_unit_index=*/CLOUD_DETAIL_TEXTURE_UNIT_INDEX, cloud_env_detail_tex_loc);

	// Restrict drawing to the band with a scissor rect rather than the viewport, so the quad still covers the whole map and the shader's map coordinates are unchanged.
	// 8 bands evenly divide the 256-row cloud_env_texture (32 rows/band), halving both mean cost and horizon-band frame spikes while keeping reflections smoothly updated.
	const int NUM_BANDS = 8;
	if(cloud_env_next_band >= 0)
	{
		const int band_h = (int)cloud_env_texture->yRes() / NUM_BANDS;
		glEnable(GL_SCISSOR_TEST);
		glScissor(0, cloud_env_next_band * band_h, (int)cloud_env_texture->xRes(), band_h);
	}

	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);

	glDisable(GL_SCISSOR_TEST);
	cloud_env_next_band = (cloud_env_next_band + 1) % NUM_BANDS;

	OpenGLProgram::useNoPrograms();

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);

	glViewport(0, 0, current_scene->viewport_w, current_scene->viewport_h); // Restore viewport

	bindTextureToTextureUnit(*this->cloud_env_texture, /*texture_unit_index=*/CLOUD_ENV_TEXTURE_UNIT_INDEX);
}


// Raymarches the cloud layer into cloud_texture at half resolution, up to the depth in the main depth buffer, then upsamples it and blends
// it into main_render_framebuffer.
void OpenGLEngine::doVolumetricCloudPass()
{
	DebugGroup debug_group("doVolumetricCloudPass()");
	TracyGpuZone("doVolumetricCloudPass");

	//----------------------------- Setup -----------------------------
	this->cloud_settings_uniform_buf_ob->updateData(/*dest offset=*/0, &current_scene->cloud_settings, sizeof(CloudGPUSettings));

	// Copy the depth buffer to main_depth_copy_texture if not already up to date (e.g. drawDecals() already copied depth and does not write depth).
	if(!main_depth_copy_up_to_date)
	{
		blitFrameBuffer(/*src_framebuffer=*/*current_scene->main_render_framebuffer, /*dest_framebuffer=*/*current_scene->main_render_copy_framebuffer,
			/*num_buffers_to_copy=*/1, /*copy_buf0_colour=*/false, /*copy_buf0_depth=*/true);
		main_depth_copy_up_to_date = true;
	}

	glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.
	glDisable(GL_DEPTH_TEST); // Don't depth test.

	bindMeshData(*unit_quad_meshdata);

	// Rebind some textures to texture units in case some other pass overwrote them.
	bindTextureToTextureUnit(*this->blue_noise_tex, /*texture_unit_index=*/BLUE_NOISE_TEXTURE_UNIT_INDEX);
	bindTextureToTextureUnit(*this->fbm_tex,        /*texture_unit_index=*/FBM_TEXTURE_UNIT_INDEX);

	//----------------------------- Raymarch the clouds at half resolution -----------------------------
	{
		DebugGroup march_debug_group("cloud raymarch");

		current_scene->cloud_framebuffer->bindForDrawing();
		glViewport(0, 0, (int)current_scene->cloud_texture->xRes(), (int)current_scene->cloud_texture->yRes());

		cloud_prog->useProgram();

		bindTextureUnitToSampler(*current_scene->main_depth_copy_texture, /*texture_unit_index=*/MAIN_DEPTH_COPY_TEXTURE_UNIT_INDEX, cloud_depth_tex_loc);
		bindTextureUnitToSampler(*this->cloud_shape_tex,                 /*texture_unit_index=*/CLOUD_SHAPE_TEXTURE_UNIT_INDEX,     cloud_shape_tex_loc);
		bindTextureUnitToSampler(*this->cloud_detail_tex,                /*texture_unit_index=*/CLOUD_DETAIL_TEXTURE_UNIT_INDEX,    cloud_detail_tex_loc);

		drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);
	}

	//----------------------------- Upsample and blend into the main render framebuffer -----------------------------
	{
		DebugGroup composite_debug_group("cloud composite");

		current_scene->main_render_framebuffer->bindForDrawing();
		assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name);
		current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Only write to the colour buffer, not the normal buffer.
		glViewport(0, 0, current_scene->viewport_w, current_scene->viewport_h); // Restore viewport

		// The shader outputs (in-scattered radiance, transmittance): colour = cloud radiance + colour * transmittance.  Leave the destination alpha alone.
		glEnable(GL_BLEND);
		glBlendFuncSeparate(/*srcRGB=*/GL_ONE, /*dstRGB=*/GL_SRC_ALPHA, /*srcAlpha=*/GL_ZERO, /*dstAlpha=*/GL_ONE);

		cloud_composite_prog->useProgram();

		bindTextureUnitToSampler(*current_scene->main_depth_copy_texture,/*texture_unit_index=*/MAIN_DEPTH_COPY_TEXTURE_UNIT_INDEX,  cloud_composite_depth_tex_loc);
		bindTextureUnitToSampler(*current_scene->cloud_texture,          /*texture_unit_index=*/CLOUD_TEXTURE_UNIT_INDEX,            cloud_composite_cloud_tex_loc);

		drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);

		glDisable(GL_BLEND);
	}

	//----------------------------- Cleanup -----------------------------
	OpenGLProgram::useNoPrograms();

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE);

	// main_depth_copy_texture stays bound to its unit: that's its standard binding, which the material programs drawn after this rely on.
	unbindTextureFromTextureUnit(*current_scene->cloud_texture, /*texture_unit_index=*/CLOUD_TEXTURE_UNIT_INDEX);

	endGPUSection(GPUSection_VolumetricClouds);
}


// Input: colour_tex_input
// Output: blur_framebuffers
void OpenGLEngine::doBloomPostProcess(OpenGLTexture* colour_tex_input)
{
	// Code to Compute gaussian blur weights:
#if 0
	float sum = 0;
	const int r = 8;
	const float stddev = 2.5;
	for(int x=-r; x<=r; ++x)
		sum += Maths::eval1DGaussian(x, /*standard dev=*/stddev);
	
	conPrint("--------------");
	for(int x=-r; x<=r; ++x)
	{
		const float offset = (float)x;
		conPrintStr(doubleLiteralString(offset) + ", ");
	}
	conPrint("");

	for(int x=-r; x<=r; ++x)
	{
		const float weight = Maths::eval1DGaussian(x, /*standard dev=*/stddev);
		const float normed_weight = weight / sum;
		conPrintStr(doubleLiteralString(normed_weight) + ", ");
	}
	conPrint("");
#endif

	if(current_scene->bloom_strength > 0)
	{
		DebugGroup debug_group2("bloom");
		TracyGpuZone("bloom");

		if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && bloom_gpu_timer->isIdle())
			bloom_gpu_timer->beginTimerQuery();

		glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.
		glDisable(GL_DEPTH_TEST); // Don't depth test

		bindMeshData(*unit_quad_meshdata);
		assert(unit_quad_meshdata->batches.size() == 1);
		const size_t unit_quad_total_buffer_offset = unit_quad_meshdata->getBatch0IndicesTotalBufferOffset();

		for(int i=0; i<(int)current_scene->downsize_target_textures.size(); ++i)
		{
			//-------------------------------- Execute downsize shader --------------------------------
			// Reads from post_dof_colour_texture or downsize_target_textures[i-1], writes to downsize_framebuffers[i]

			current_scene->downsize_framebuffers[i]->bindForDrawing(); // Target downsize_framebuffers[i]
			glViewport(0, 0, (int)current_scene->downsize_framebuffers[i]->xRes(), (int)current_scene->downsize_framebuffers[i]->yRes()); // Set viewport to target texture size

			OpenGLProgram* use_downsize_prog = (i == 0) ? downsize_from_main_buf_prog.ptr() : downsize_prog.ptr();
			use_downsize_prog->useProgram();

			glUniform1i(use_downsize_prog->user_uniform_info[0].loc, /*val=*/(int)current_scene->downsize_framebuffers[i]->xRes()); // Set dest_xres
			glUniform1i(use_downsize_prog->user_uniform_info[1].loc, /*val=*/(int)current_scene->downsize_framebuffers[i]->yRes()); // Set dest_yres

			OpenGLTexture* src_texture = (i == 0) ? colour_tex_input : current_scene->downsize_target_textures[i - 1].ptr();
			bindTextureUnitToSampler(*src_texture, /*texture_unit_index=*/0, /*sampler_uniform_location=*/use_downsize_prog->albedo_texture_loc);

			//if((i == 0) && use_order_indep_transparency)
			//{
			//	bindTextureUnitToSampler(*transparent_accum_copy_texture,    /*texture_unit_index=*/1, /*sampler_uniform_location=*/use_downsize_prog->user_uniform_info[DOWNSIZE_TRANSPARENT_ACCUM_TEX_UNIFORM_INDEX].loc);
			//	bindTextureUnitToSampler(*total_transmittance_copy_texture,  /*texture_unit_index=*/2, /*sampler_uniform_location=*/use_downsize_prog->user_uniform_info[DOWNSIZE_TOTAL_TRANSMITTANCE_TEX_UNIFORM_INDEX].loc);
			//}
			drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_total_buffer_offset, unit_quad_meshdata->vbo_handle.base_vertex); // Draw quad


			//-------------------------------- Execute blur shader in x direction --------------------------------
			// Reads from downsize_target_textures[i], writes to blur_framebuffers_x[i]/blur_target_textures_x[i].

			current_scene->blur_framebuffers_x[i]->bindForDrawing(); // Target blur_framebuffers_x[i]

			gaussian_blur_prog->useProgram();

			glUniform1i(gaussian_blur_prog->user_uniform_info[0].loc, /*val=*/1); // Set blur_x = 1

			bindTextureUnitToSampler(*current_scene->downsize_target_textures[i], /*texture_unit_index=*/0, /*sampler_uniform_location=*/gaussian_blur_prog->albedo_texture_loc);

			drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_total_buffer_offset, unit_quad_meshdata->vbo_handle.base_vertex); // Draw quad


			//-------------------------------- Execute blur shader in y direction --------------------------------
			// Reads from blur_target_textures_x[i], writes to blur_framebuffers[i]/blur_target_textures[i].

			current_scene->blur_framebuffers[i]->bindForDrawing(); // Target blur_framebuffers[i]

			glUniform1i(gaussian_blur_prog->user_uniform_info[0].loc, /*val=*/0); // Set blur_x = 0

			bindTextureUnitToSampler(*current_scene->blur_target_textures_x[i], /*texture_unit_index=*/0, /*sampler_uniform_location=*/gaussian_blur_prog->albedo_texture_loc);

			drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_total_buffer_offset, unit_quad_meshdata->vbo_handle.base_vertex); // Draw quad
		}

		//----------------------------- Cleanup -----------------------------
		unbindTextureFromTextureUnit(GL_TEXTURE_2D, /*texture_unit_index=*/0);
		unbindTextureFromTextureUnit(GL_TEXTURE_2D, /*texture_unit_index=*/1);
		unbindTextureFromTextureUnit(GL_TEXTURE_2D, /*texture_unit_index=*/2);
		OpenGLProgram::useNoPrograms();
		glDepthMask(GL_TRUE); // Restore writing to z-buffer.
		glEnable(GL_DEPTH_TEST);
	
		glViewport(0, 0, current_scene->viewport_w, current_scene->viewport_h); // Restore viewport


		if(query_profiling_enabled && bloom_gpu_timer->isRunning())
			bloom_gpu_timer->endTimerQuery();
	}

	endGPUSection(GPUSection_Bloom);
}


// Final imaging adds together bloom results, and does tonemapping
// See final_imaging_frag_shader.glsl
void OpenGLEngine::doFinalImaging(OpenGLTexture* colour_tex_input)
{
	DebugGroup debug_group3("imaging");
	TracyGpuZone("imaging");
	if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && final_imaging_gpu_timer->isIdle())
		final_imaging_gpu_timer->beginTimerQuery();

	//----------------------------- Setup -----------------------------
	// Bind requested target frame buffer as output buffer
	glBindFramebuffer(GL_DRAW_FRAMEBUFFER, this->target_frame_buffer ? this->target_frame_buffer->buffer_name : 0);

	glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.
	glDisable(GL_DEPTH_TEST); // Don't depth test

	final_imaging_prog->useProgram();

	bindMeshData(*unit_quad_meshdata);
	assert(unit_quad_meshdata->batches.size() == 1);

	bindTextureUnitToSampler(*colour_tex_input, /*texture_unit_index=*/0, /*sampler_uniform_location=*/final_imaging_prog->albedo_texture_loc);

	//if(use_order_indep_transparency)
	//{
	//	// Bind transparent_accum_texture as texture_2 with texture unit 1
	//	bindTextureUnitToSampler(*transparent_accum_copy_texture, /*texture_unit_index=*/1, /*sampler_uniform_location=*/final_imaging_prog->user_uniform_info[FINAL_IMAGING_TRANSPARENT_ACCUM_TEX_UNIFORM_INDEX].loc);
	//
	//	// Bind total_transmittance_texture as texture_2 with texture unit 2
	//	bindTextureUnitToSampler(*total_transmittance_copy_texture, /*texture_unit_index=*/2, /*sampler_uniform_location=*/final_imaging_prog->user_uniform_info[FINAL_IMAGING_TOTAL_TRANSMITTANCE_TEX_UNIFORM_INDEX].loc);
	//}
			
	// Bind water_colour_texture with texture unit 3
//	bindTextureUnitToSampler(*water_colour_texture, /*texture_unit_index=*/3, /*sampler_uniform_location=*/final_imaging_prog->user_uniform_info[FINAL_IMAGING_WATER_COLOUR_TEX_UNIFORM_INDEX].loc);


	glUniform1f(final_imaging_prog->user_uniform_info[FINAL_IMAGING_BLOOM_STRENGTH_UNIFORM_INDEX].loc, current_scene->bloom_strength); // Set bloom_strength uniform
	glUniform1f(final_imaging_prog->user_uniform_info[FINAL_IMAGING_EXPOSURE_FACTOR_UNIFORM_INDEX].loc, current_scene->exposure_factor); // Set exposure_factor uniform
	glUniform1f(final_imaging_prog->user_uniform_info[FINAL_IMAGING_SATURATION_MULTIPLIER_UNIFORM_INDEX].loc, current_scene->saturation_multiplier); // Set saturation_multiplier uniform

	// Bind blur_target_textures
	// We need to bind these textures even when bloom_strength == 0, or we get runtime opengl errors.
	for(int i=0; i<NUM_BLUR_DOWNSIZES; ++i)
		bindTextureUnitToSampler(*current_scene->blur_target_textures[i], /*texture_unit_index=*/4 + i, /*sampler_uniform_location=*/final_imaging_prog->user_uniform_info[FINAL_IMAGING_BLUR_TEX_UNIFORM_START + i].loc);

	//----------------------------- Draw the quad -----------------------------
	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);


	//----------------------------- Cleanup -----------------------------
	OpenGLProgram::useNoPrograms();

	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE); // Restore writing to z-buffer.


	// Unbind textures from texture units.  Otherwise we get errors in Chrome: "GL_INVALID_OPERATION: Feedback loop formed between Framebuffer and active Texture."
	unbindTextureFromTextureUnit(*colour_tex_input, /*texture_unit_index=*/0);
	//if(use_order_indep_transparency)
	//{
	//	unbindTextureFromTextureUnit(*transparent_accum_copy_texture, /*texture_unit_index=*/1);
	//	unbindTextureFromTextureUnit(*total_transmittance_copy_texture, /*texture_unit_index=*/2);
	//}
	for(int i=0; i<NUM_BLUR_DOWNSIZES; ++i)
		unbindTextureFromTextureUnit(*current_scene->blur_target_textures[i], /*texture_unit_index=*/4 + i);
	

	// Now that we are done rendering, and we have run the final imaging pass that writes to target framebuffer, we don't need
	// the contents of main_render_framebuffer or main_render_copy_framebuffer any more.
	// NOTE: code disabled until it will actually be used (e.g. offscreen rendering is done on mobile)
	// main_render_framebuffer     ->discardContents(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_DEPTH_ATTACHMENT);
	// main_render_copy_framebuffer->discardContents(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_DEPTH_ATTACHMENT);
	// glBindFramebuffer(GL_DRAW_FRAMEBUFFER, this->target_frame_buffer.nonNull() ? this->target_frame_buffer->buffer_name : 0); // Restore framebuffer binding

	if(query_profiling_enabled && final_imaging_gpu_timer->isRunning())
		final_imaging_gpu_timer->endTimerQuery();

	endGPUSection(GPUSection_FinalImaging);
}


// As well as rendering the depth maps, this computes each cascade's depth bias scale for
// getShadowMappingSunVisFactor() in frag_utils.glsl, since the ortho volumes it needs are built here.
void OpenGLEngine::renderToShadowMapDepthBuffer()
{
	assertCurrentProgramIsZero();

	if(current_scene->shadow_mapping)
	{
		DebugGroup debug_group("renderToShadowMapDepthBuffer()");
		TracyGpuZone("renderToShadowMapDepthBuffer");

		ZoneScopedN("Shadow depth draw"); // Tracy profiler

		if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && dynamic_depth_draw_gpu_timer->isIdle())
			dynamic_depth_draw_gpu_timer->beginTimerQuery();

		//-------------------- Draw dynamic depth textures ----------------
		current_scene->shadow_mapping->bindDepthTexFrameBufferAsTarget();

		glDrawBuffers(/*num=*/0, NULL); // Don't draw to any colour buffers. (there are none attached to the frame buffer anyway)

		glClearDepthf(1.f);
		glClear(GL_DEPTH_BUFFER_BIT); // NOTE: not affected by current viewport dimensions.

		// Use opengl-default clip coords
#if !defined(OSX)
		if(use_reverse_z)
			glClipControl(GL_LOWER_LEFT, GL_NEGATIVE_ONE_TO_ONE);
#endif
		glDepthFunc(GL_LESS);

		const int per_map_h = current_scene->shadow_mapping->dynamic_h / current_scene->shadow_mapping->numDynamicDepthTextures();

		num_prog_changes = 0;
		uint32 num_face_culling_changes = 0;
		uint32 num_batches_bound = 0;
		num_vao_binds = 0;
		num_vbo_binds = 0;

		for(int ti=0; ti<current_scene->shadow_mapping->numDynamicDepthTextures(); ++ti)
		{
			DebugGroup debug_group2("dynamic depth draw");
			// Timer timer;

			glViewport(0, ti*per_map_h, current_scene->shadow_mapping->dynamic_w, per_map_h);

			// Compute the 8 points making up the corner vertices of this slice of the view frustum
			float near_dist = (float)std::pow<double>(current_scene->shadow_mapping->getDynamicDepthTextureScaleMultiplier(), ti);
			float far_dist = near_dist * current_scene->shadow_mapping->getDynamicDepthTextureScaleMultiplier();
			if(ti == 0)
				near_dist = 0.01f;
			else
				near_dist = near_dist * 0.8f; // Corresponds to edge_dist = 0.8f * DEPTH_TEXTURE_SCALE_MULT; in phong_frag_shader.glsl.

			Vec4f frustum_verts_ws[8];
			calcCamFrustumVerts(near_dist, far_dist, frustum_verts_ws);

			// Get a basis for our distance map, where k is the direction to the sun.
			const Vec4f k = current_scene->sun_dir; // dir to sun
			const Vec4f i = shadowMapRightWS(current_scene->sun_dir); // right
			const Vec4f j = crossProduct(k, i); // up

			assert(k.isUnitLength());

			const Matrix4f view_matrix = Matrix4f::fromRows(i, j, k, Vec4f(0, 0, 0, 1)); // world to sun space

			js::AABBox sun_space_bounds = js::AABBox::emptyAABBox();
			for(int z=0; z<8; ++z)
				sun_space_bounds.enlargeToHoldPoint(view_matrix * frustum_verts_ws[z]);

			// We want objects some distance outside of the view frustum to be able to cast shadows as well
			const float max_shadowing_dist = 250.f;
			const float use_max_k = sun_space_bounds.max_[2] + max_shadowing_dist; // extend k bound to encompass max_shadowing_dist from max_k.

			const float near_signed_dist = -use_max_k; // k is towards sun so negate
			const float far_signed_dist  = -sun_space_bounds.min_[2]; // k is towards sun so negate

			const int tile_h = current_scene->shadow_mapping->dynamic_h / current_scene->shadow_mapping->numDynamicDepthTextures();
			const float xw_ws = sun_space_bounds.max_[0] - sun_space_bounds.min_[0];
			const float yw_ws = sun_space_bounds.max_[1] - sun_space_bounds.min_[1];
			// Divide the AABB by (res - 1) rather than res, so the volume ends up one texel wider than the AABB.
			// The snap below moves its origin down by up to a texel, and this is what keeps its far side from
			// falling short of the AABB as a result.
			const float texel_w = xw_ws / (current_scene->shadow_mapping->dynamic_w - 1);
			const float texel_h = yw_ws / (tile_h - 1);

			// The volume is fitted to the frustum's sun-space AABB, so it slides continuously as the camera moves.
			// That re-rasterises the depth map onto a different texel grid every frame: a given world point falls in
			// a different texel each frame, and its shadow edge crawls.  Snapping the volume's origin down to a
			// whole number of texels means it can only translate in whole texel steps, so a world point keeps
			// landing in the same texel and edges hold still.
			//
			// NOTE: this only stabilises translation.  Turning the camera still resizes the AABB, which changes the
			// texel size and so the grid itself, and the map re-rasterises.  Fixing that too means the volume can't
			// be allowed to resize continuously - either quantise the extents so they change in discrete steps, or
			// size it from something rotation invariant.
			const float left   = Maths::roundDownToMultipleFloating(sun_space_bounds.min_[0], texel_w);
			const float bottom = Maths::roundDownToMultipleFloating(sun_space_bounds.min_[1], texel_h);

			const Matrix4f proj_matrix = orthoMatrix(
				left,   left   + texel_w * current_scene->shadow_mapping->dynamic_w, // left, right
				bottom, bottom + texel_h * tile_h, // bottom, top
				near_signed_dist, far_signed_dist // near, far
			);

			// Depth bias scale for this cascade: the normalised depth change over one texel of the receiver plane,
			// per unit of tan(theta).  The tile is square in pixels but the ortho volume is the AABB of the frustum
			// in sun space, so the two axes generally have different world texel sizes - take the larger, since the
			// bias has to cover the worst tap direction.
			current_scene->shadow_mapping->dynamic_cascade_bias_scale[ti] = myMax(texel_w, texel_h) / (far_signed_dist - near_signed_dist);

			// conPrint("Setting dynamic_cascade_bias_scale[" + toString(ti) + "] to " + toString(current_scene->shadow_mapping->dynamic_cascade_bias_scale[ti]));

			Planef clip_planes[18]; // Usually there should be <= 12 clip planes, 18 is the max possible based on the code flow in computeShadowFrustumClipPlanes.
			const int num_clip_planes_used = computeShadowFrustumClipPlanes(frustum_verts_ws, current_scene->sun_dir, max_shadowing_dist, clip_planes);

			js::AABBox shadow_vol_aabb = js::AABBox::emptyAABBox(); // AABB of shadow rendering volume.
			for(int z=0; z<8; ++z)
			{
				shadow_vol_aabb.enlargeToHoldPoint(frustum_verts_ws[z]);
				shadow_vol_aabb.enlargeToHoldPoint(frustum_verts_ws[z] + current_scene->sun_dir * max_shadowing_dist);
			}
			
			// We need to use a texcoord bias matrix to go from [-1, 1] to [0, 1] coord range.
			const Matrix4f texcoord_bias(
				Vec4f(0.5f, 0, 0, 0), // col 0
				Vec4f(0, 0.5f, 0, 0), // col 1
				Vec4f(0, 0, 0.5f, 0), // col 2
				Vec4f(0.5f, 0.5f, 0.5f, 1) // col 3
			);

			const float y_scale  =       1.f / current_scene->shadow_mapping->numDynamicDepthTextures();
			const float y_offset = (float)ti / current_scene->shadow_mapping->numDynamicDepthTextures();
			const Matrix4f cascade_selection_matrix(
				Vec4f(1, 0, 0, 0), // col 0
				Vec4f(0, y_scale, 0, 0), // col 1
				Vec4f(0, 0, 1, 0), // col 2
				Vec4f(0, y_offset, 0, 1) // col 3
			);
			// Save shadow_tex_matrix that the shaders like phong will use.
			current_scene->shadow_mapping->dynamic_tex_matrix[ti] = cascade_selection_matrix * texcoord_bias * proj_matrix * view_matrix;


			// Update shared uniforms
			{
				SharedVertUniforms uniforms;
				std::memset((void*)&uniforms, 0, sizeof(SharedVertUniforms)); // Zero because we are not going to set all uniforms.
				uniforms.proj_matrix = proj_matrix;
				uniforms.view_matrix = view_matrix;
				uniforms.campos_ws = current_scene->cam_to_world.getColumn(3);
				uniforms.vert_sundir_ws = current_scene->sun_dir;
				uniforms.vert_uniforms_time = current_time;
				uniforms.wind_strength = current_scene->wind_strength;
				this->shared_vert_uniform_buf_ob->updateData(/*dest offset=*/0, &uniforms, sizeof(SharedVertUniforms));
			}


			// Draw fully opaque batches - batches with a material that is not transparent and doesn't use alpha testing.

			temp_batch_draw_info.reserve(current_scene->objects.size());
			temp_batch_draw_info.resize(0);

			const Vec4f size_threshold_v = Vec4f((sun_space_bounds.max_[0] - sun_space_bounds.min_[0]) * 0.002f);

			//uint64 num_drawn = 0;
			//uint64 num_frustum_culled = 0;
			//uint64 num_too_small = 0;
			const GLObjectRef* const current_scene_obs = current_scene->objects.vector.data();
			const size_t current_scene_obs_size        = current_scene->objects.vector.size();
			for(size_t q=0; q<current_scene_obs_size; ++q)
			{
				// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
				if(q + 16 < current_scene_obs_size)
				{	
					_mm_prefetch((const char*)(&current_scene_obs[q + 16]->aabb_ws), _MM_HINT_T0);
					_mm_prefetch((const char*)(&current_scene_obs[q + 16]->aabb_ws) + 64, _MM_HINT_T0);
				}

				const GLObject* const ob = current_scene_obs[q].ptr();
				const js::AABBox ob_aabb_ws = ob->aabb_ws;
				if(AABBIntersectsFrustum(clip_planes, num_clip_planes_used, shadow_vol_aabb, ob_aabb_ws))
				{
					if(allTrue(parallelLessThan(ob_aabb_ws.max_ - ob_aabb_ws.min_, size_threshold_v)))
					{
						//num_too_small++;
						continue;
					}
					
					const size_t ob_depth_draw_batches_size                  = ob->depth_draw_batches.size();
					const GLObjectBatchDrawInfo* const ob_depth_draw_batches = ob->depth_draw_batches.data();
					for(size_t z=0; z<ob_depth_draw_batches_size; ++z)
					{
						const uint32 prog_index_and_face_culling = ob_depth_draw_batches[z].getProgramIndexAndFaceCulling();

						BatchDrawInfo info(
							prog_index_and_face_culling,
							ob->vao_and_vbo_key,
							ob, // object ptr
							(uint32)z // batch index
						);
						temp_batch_draw_info.push_back(info);
					}
					//num_drawn++;
				}
				//else
				//	num_frustum_culled++;
			}

			sortBatchDrawInfos();

			// Draw sorted batches
			uint32 current_prog_index_and_face_culling = SHIFTED_CULL_BACKFACE_BITS | 1000000;
			glEnable(GL_CULL_FACE);
			glCullFace(GL_BACK);

			const BatchDrawInfo* const batch_draw_info_data = temp_batch_draw_info.data();
			const size_t batch_draw_info_size = temp_batch_draw_info.size();
			for(size_t z=0; z<batch_draw_info_size; ++z)
			{
				const BatchDrawInfo& info = batch_draw_info_data[z];
				const GLObjectBatchDrawInfo& batch = info.ob->depth_draw_batches[info.batch_i];
				const uint32 prog_index_and_face_culling = batch.getProgramIndexAndFaceCulling();
				if(prog_index_and_face_culling != current_prog_index_and_face_culling)
				{
					ZoneScopedN("changing prog or face culling"); // Tracy profiler

					if(use_multi_draw_indirect)
						submitBufferedDrawCommands(); // Flush existing draw commands

					const uint32 face_culling      = prog_index_and_face_culling         & ISOLATE_FACE_CULLING_MASK;
					const uint32 prev_face_culling = current_prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK;
					if(face_culling != prev_face_culling)
					{
						setFaceCulling(face_culling);
						num_face_culling_changes++;
					}

					const uint32 prog_index = prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK;
					if(prog_index != (current_prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK)) // If prog index changed:
					{
						const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();
						// conPrint("---- Changed to program " + prog->prog_name + " (index " + toString(prog_index) + ") ----");
						prog->useProgram();
						current_bound_prog = prog;
						current_bound_prog_index = prog_index;
						current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.
						setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
						num_prog_changes++;
					}

					current_prog_index_and_face_culling = prog_index_and_face_culling;
				}

				bindMeshData(*info.ob);
				num_batches_bound++;

				drawBatchWithDenormalisedData(*info.ob, batch, info.batch_i);
			}

			flushDrawCommandsAndUnbindPrograms();

			// conPrint("Level " + toString(ti) + ": " + toString(num_drawn) + " / " + toString(current_scene_obs_size) + " obs drawn, " + toString(num_too_small) + " too small, " + toString(num_frustum_culled) + 
			//		" frustum culled (CPU time: " + timer.elapsedStringMSWIthNSigFigs(4) + ")");
		}

		current_scene->shadow_mapping->unbindFrameBuffer();

		if(query_profiling_enabled && dynamic_depth_draw_gpu_timer->isRunning())
			dynamic_depth_draw_gpu_timer->endTimerQuery();
		//-------------------- End draw dynamic depth textures ----------------

		//-------------------- Draw static depth textures ----------------
		
		/*
		We will update the different static cascades only every N frames, and in a staggered fashion.

		target depth tex 0:
		buffer clear
		draw ob set 0
		draw ob set 1
		draw ob set 2
		draw ob set 3
		depth tex 1:
		ob set 0
		ob set 1
		ob set 2
		ob set 3
		depth tex 2:
		ob set 0
		ob set 1
		ob set 2
		ob set 3
		depth tex 0:
		ob set 0 etc..
		*/
		if(current_scene->shadow_mapping->haveStaticDepthTextures())
		{
			DebugGroup debug_group2("static depth draw");

			if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && static_depth_draw_gpu_timer->isIdle())
				static_depth_draw_gpu_timer->beginTimerQuery();

			// Bind the non-current ('other') static depth map.  We will render to that.
			const int other_index = (current_scene->shadow_mapping->cur_static_depth_tex + 1) % 2;

			current_scene->shadow_mapping->bindStaticDepthTexFrameBufferAsTarget(other_index);

			glDrawBuffers(/*num=*/0, NULL); // Don't draw to any colour buffers. (there are none attached to the frame buffer anyway)

			const uint32 ti = (current_scene->shadow_mapping_frame_num % 12) / 4; // Texture index, in [0, numStaticDepthTextures)
			const uint32 ob_set = current_scene->shadow_mapping_frame_num % 4;    // Object set, in [0, 4)

			{
				//conPrint("At frame " + toString(shadow_mapping_frame_num) + ", drawing static cascade " + toString(ti));

				const int static_per_map_h = current_scene->shadow_mapping->static_h / current_scene->shadow_mapping->numStaticDepthTextures();
				glViewport(/*x=*/0, /*y=*/ti*static_per_map_h, /*width=*/current_scene->shadow_mapping->static_w, /*height=*/static_per_map_h);

				if(ob_set == 0)
				{
					glDisable(GL_CULL_FACE);
					partiallyClearBuffer(Vec2f(0, 0), Vec2f(1, 1)); // Clobbers depth func
					glDepthFunc(GL_LESS); // restore depth func
				}

				// Half-width in x and y directions in metres of static depth texture at this cascade level.
				float w;
				if(current_scene->camera_type == OpenGLScene::CameraType_Perspective)
				{
					if(ti == 0)
						w = 64;
					else if(ti == 1)
						w = 256;
					else
						w = 1024;
				}
				else if(current_scene->camera_type == OpenGLScene::CameraType_Orthographic || current_scene->camera_type == OpenGLScene::CameraType_DiagonalOrthographic)
				{
					w = current_scene->use_sensor_width;
				}
				else
				{
					assert(0);
					w = 64;
				}


				const float h = myMin(w, 256.f); // Half-height (in z direction)

				// Get a bounding AABB centered on camera.
				// Quantise camera coords to avoid shimmering artifacts when moving camera.
				const Vec4f campos_ws = this->getCameraPositionWS();
				const float quant_w = 10;
				const Vec4f cur_vol_centre(
					floor(campos_ws[0] / quant_w) * quant_w, 
					floor(campos_ws[1] / quant_w) * quant_w, 
					floor(campos_ws[2] / quant_w) * quant_w, 1.f);

				// Record the volume centre and terrain min z, make sure we use the same ones when rendering other objects
				Vec4f vol_centre;
				float terrain_min_z;
				if(ob_set == 0)
				{
					vol_centre = cur_vol_centre;
					current_scene->shadow_mapping->vol_centres[other_index * ShadowMapping::NUM_STATIC_DEPTH_TEXTURES + ti] = cur_vol_centre;

					if(current_scene->terrain_z_query_handler)
						terrain_min_z = current_scene->terrain_z_query_handler->getMinTerrainZForRegion(vol_centre[0] - w, vol_centre[1] - w, 2*w);
					else
						terrain_min_z = -1.0e10f;
					current_scene->shadow_mapping->terrain_min_z[other_index * ShadowMapping::NUM_STATIC_DEPTH_TEXTURES + ti] = terrain_min_z;
				}
				else
				{
					vol_centre    = current_scene->shadow_mapping->vol_centres  [other_index * ShadowMapping::NUM_STATIC_DEPTH_TEXTURES + ti]; // Use saved volume centre
					terrain_min_z = current_scene->shadow_mapping->terrain_min_z[other_index * ShadowMapping::NUM_STATIC_DEPTH_TEXTURES + ti]; // Use saved terrain min z
				}


				Vec4f frustum_verts_ws[8];
				frustum_verts_ws[0] = vol_centre + Vec4f(-w,-w,-h,0);
				frustum_verts_ws[1] = vol_centre + Vec4f( w,-w,-h,0);
				frustum_verts_ws[2] = vol_centre + Vec4f( w,-w, h,0);
				frustum_verts_ws[3] = vol_centre + Vec4f(-w,-w, h,0);
				frustum_verts_ws[4] = vol_centre + Vec4f(-w, w,-h,0);
				frustum_verts_ws[5] = vol_centre + Vec4f( w, w,-h,0);
				frustum_verts_ws[6] = vol_centre + Vec4f( w, w, h,0);
				frustum_verts_ws[7] = vol_centre + Vec4f(-w, w, h,0);

				// Shadow receiving volume doesn't need to extend below the terrain.  
				// terrain_min_z is a lower bound on the terrain z values over the shadow receiving x,y region.
				const float use_terrain_min_z = myMin(terrain_min_z, vol_centre[2] + h - 0.1f); // Make sure the AABB is not empty - don't use terrain_min_z >= AABB max z. 
				for(int i=0; i<8; ++i)
					(frustum_verts_ws[i])[2] = myMax((frustum_verts_ws[i])[2], use_terrain_min_z);

				const Vec4f k = current_scene->sun_dir;
				const Vec4f i = shadowMapRightWS(current_scene->sun_dir); // right
				const Vec4f j = crossProduct(k, i); // up

				assert(k.isUnitLength());

				const Matrix4f view_matrix = Matrix4f::fromRows(i, j, k, Vec4f(0, 0, 0, 1));

				js::AABBox sun_space_bounds = js::AABBox::emptyAABBox();
				for(int z=0; z<8; ++z)
					sun_space_bounds.enlargeToHoldPoint(view_matrix * frustum_verts_ws[z]);


				const float max_shadowing_dist = 250.0f;
				const float use_max_k = sun_space_bounds.max_[2] + max_shadowing_dist; // extend k bound to encompass max_shadowing_dist from max_k.

				const float near_signed_dist = -use_max_k; // k is towards sun so negate
				const float far_signed_dist  = -sun_space_bounds.min_[2]; // k is towards sun so negate

				const float xw_ws = sun_space_bounds.max_[0] - sun_space_bounds.min_[0];
				const float yw_ws = sun_space_bounds.max_[1] - sun_space_bounds.min_[1];
				// (res - 1) rather than res, for the same reason as in the dynamic cascade loop above.
				const float texel_w = xw_ws / (current_scene->shadow_mapping->static_w - 1);
				const float texel_h = yw_ws / (static_per_map_h - 1);

				// Snap the volume's origin to the texel grid, as for the dynamic cascades above - see the comment
				// there.  vol_centre is already quantised, but to 10 m along the world axes, which is not a whole
				// number of texels in sun space, so every time the camera crosses a quantisation boundary the map
				// still re-rasterises onto a shifted grid.
				//
				// These volumes are boxes of a fixed size centred on the camera, not fitted to the view frustum, so
				// their sun-space extents depend only on the sun direction.  Turning the camera doesn't resize them,
				// which means snapping alone fully stabilises them until the sun moves.
				const float left   = Maths::roundDownToMultipleFloating(sun_space_bounds.min_[0], texel_w);
				const float bottom = Maths::roundDownToMultipleFloating(sun_space_bounds.min_[1], texel_h);

				const Matrix4f proj_matrix = orthoMatrix(
					left,   left   + texel_w * current_scene->shadow_mapping->static_w, // left, right
					bottom, bottom + texel_h * static_per_map_h, // bottom, top
					near_signed_dist, far_signed_dist // near, far
				);


				Planef clip_planes[18]; // Usually there should be <= 12 clip planes, 18 is the max possible based on the code flow in computeShadowFrustumClipPlanes.
				const int num_clip_planes_used = computeShadowFrustumClipPlanes(frustum_verts_ws, current_scene->sun_dir, max_shadowing_dist, clip_planes);

				js::AABBox shadow_vol_aabb = js::AABBox::emptyAABBox(); // AABB of shadow rendering volume.
				for(int z=0; z<8; ++z)
				{
					shadow_vol_aabb.enlargeToHoldPoint(frustum_verts_ws[z]);
					shadow_vol_aabb.enlargeToHoldPoint(frustum_verts_ws[z] + current_scene->sun_dir * max_shadowing_dist);
				}

				// We need to use a texcoord bias matrix to go from [-1, 1] to [0, 1] coord range.
				const Matrix4f texcoord_bias(
					Vec4f(0.5f, 0, 0, 0), // col 0
					Vec4f(0, 0.5f, 0, 0), // col 1
					Vec4f(0, 0, 0.5f, 0), // col 2
					Vec4f(0.5f, 0.5f, 0.5f, 1) // col 3
				);

				const float y_scale =        1.f / current_scene->shadow_mapping->numStaticDepthTextures();
				const float y_offset = (float)ti / current_scene->shadow_mapping->numStaticDepthTextures();
				const Matrix4f cascade_selection_matrix(
					Vec4f(1, 0, 0, 0), // col 0
					Vec4f(0, y_scale, 0, 0), // col 1
					Vec4f(0, 0, 1, 0), // col 2
					Vec4f(0, y_offset, 0, 1) // col 3
				);

				// Save shadow_tex_matrix that the shaders like phong will use.
				if(ob_set == 0)
				{
					current_scene->shadow_mapping->static_tex_matrix[ShadowMapping::NUM_STATIC_DEPTH_TEXTURES * other_index + ti] = cascade_selection_matrix * texcoord_bias * proj_matrix * view_matrix;

					// Depth bias scale for this cascade - see the equivalent code in the dynamic cascade loop above.
					current_scene->shadow_mapping->static_cascade_bias_scale[ShadowMapping::NUM_STATIC_DEPTH_TEXTURES * other_index + ti] =
						myMax(texel_w, texel_h) / (far_signed_dist - near_signed_dist);

					// conPrint("Setting static_cascade_bias_scale[" + toString(ti) + "] to " + toString(current_scene->shadow_mapping->static_cascade_bias_scale[ShadowMapping::NUM_STATIC_DEPTH_TEXTURES * other_index + ti]));
				}

				// Draw fully opaque batches - batches with a material that is not transparent and doesn't use alpha testing.
				Timer timer3;
				
				// Update shared uniforms
				{
					SharedVertUniforms uniforms;
					std::memset((void*)&uniforms, 0, sizeof(SharedVertUniforms)); // Zero because we are not going to set all uniforms.
					uniforms.proj_matrix = proj_matrix;
					uniforms.view_matrix = view_matrix;
					uniforms.campos_ws = current_scene->cam_to_world.getColumn(3);
					uniforms.vert_sundir_ws = current_scene->sun_dir;
					uniforms.vert_uniforms_time = current_time;
					uniforms.wind_strength = current_scene->wind_strength;
					this->shared_vert_uniform_buf_ob->updateData(/*dest offset=*/0, &uniforms, sizeof(SharedVertUniforms));
				}


				temp_batch_draw_info.reserve(current_scene->objects.size());
				temp_batch_draw_info.resize(0);

				const Vec4f size_threshold_v = Vec4f((sun_space_bounds.max_[0] - sun_space_bounds.min_[0]) * 0.001f);
				
				//uint64 num_drawn = 0;
				//uint64 num_frustum_culled = 0;
				//uint64 num_too_small = 0;
				const GLObjectRef* const current_scene_obs = current_scene->objects.vector.data();
				const size_t current_scene_obs_size        = current_scene->objects.vector.size();
				for(size_t q=0; q<current_scene_obs_size; ++q)
				{
					// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
					if(q + 16 < current_scene_obs_size)
					{	
						_mm_prefetch((const char*)(&current_scene_obs[q + 16]->aabb_ws), _MM_HINT_T0);
						_mm_prefetch((const char*)(&current_scene_obs[q + 16]->aabb_ws) + 64, _MM_HINT_T0);
					}

					const GLObject* const ob = current_scene_obs[q].ptr();
					if((ob->random_num & 0x3) == ob_set) // Only draw objects in ob_set (check by comparing lowest 2 bits with ob_set)
					{
						const js::AABBox ob_aabb_ws = ob->aabb_ws;
						if(AABBIntersectsFrustum(clip_planes, num_clip_planes_used, shadow_vol_aabb, ob_aabb_ws))
						{
							if(allTrue(parallelLessThan(ob_aabb_ws.max_ - ob_aabb_ws.min_, size_threshold_v)))
							{
								//num_too_small++;
								continue;
							}

							const size_t ob_depth_draw_batches_size                  = ob->depth_draw_batches.size();
							const GLObjectBatchDrawInfo* const ob_depth_draw_batches = ob->depth_draw_batches.data();
							for(size_t z = 0; z < ob_depth_draw_batches_size; ++z)
							{
								const uint32 prog_index_and_face_culling = ob_depth_draw_batches[z].getProgramIndexAndFaceCulling();

								BatchDrawInfo info(
									prog_index_and_face_culling,
									ob->vao_and_vbo_key,
									ob, // object ptr
									(uint32)z // batch index
								);
								temp_batch_draw_info.push_back(info);
							}
							//num_drawn++;
						}
						//else
						//	num_frustum_culled++;
					}
				}

				sortBatchDrawInfos();

				// Draw sorted batches
				uint32 current_prog_index_and_face_culling = SHIFTED_CULL_BACKFACE_BITS | 1000000;
				glEnable(GL_CULL_FACE);
				glCullFace(GL_BACK);

				const BatchDrawInfo* const batch_draw_info_data = temp_batch_draw_info.data();
				const size_t batch_draw_info_size = temp_batch_draw_info.size();
				for(size_t z=0; z<batch_draw_info_size; ++z)
				{
					const BatchDrawInfo& info = batch_draw_info_data[z];
					const GLObjectBatchDrawInfo& batch = info.ob->depth_draw_batches[info.batch_i];
					const uint32 prog_index_and_face_culling = batch.getProgramIndexAndFaceCulling();
					if(prog_index_and_face_culling != current_prog_index_and_face_culling)
					{
						ZoneScopedN("changing prog"); // Tracy profiler

						if(use_multi_draw_indirect)
							submitBufferedDrawCommands(); // Flush existing draw commands

						const uint32 face_culling      = prog_index_and_face_culling         & ISOLATE_FACE_CULLING_MASK;
						const uint32 prev_face_culling = current_prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK;
						if(face_culling != prev_face_culling)
						{
							setFaceCulling(face_culling);
							num_face_culling_changes++;
						}

						const uint32 prog_index = prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK;
						if(prog_index != (current_prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK)) // If prog index changed:
						{
							const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();
							// conPrint("---- Changed to program " + prog->prog_name + " (index " + toString(prog_index) + ") ----");
							prog->useProgram();
							current_bound_prog = prog;
							current_bound_prog_index = prog_index;
							current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.
							setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
							num_prog_changes++;
						}

						current_prog_index_and_face_culling = prog_index_and_face_culling;
					}

					bindMeshData(*info.ob);
					num_batches_bound++;
					
					drawBatchWithDenormalisedData(*info.ob, batch, info.batch_i);
				}

				flushDrawCommandsAndUnbindPrograms();

				//conPrint("Static shadow map level " + toString(ti) + ": ob set: " + toString(ob_set) + " " + toString(num_drawn) + " / " + toString(current_scene->objects.size()) + " drawn. " + 
				//	"num_frustum_culled: " + toString(num_frustum_culled) + ", num_too_small: " + toString(num_too_small ) + " (CPU time: " + timer3.elapsedStringNSigFigs(3) + ")");
			}

			current_scene->shadow_mapping->unbindFrameBuffer();

			if(current_scene->shadow_mapping_frame_num % 12 == 11) // If we just finished drawing to our 'other' depth map, swap cur and other
				current_scene->shadow_mapping->setCurStaticDepthTex((current_scene->shadow_mapping->cur_static_depth_tex + 1) % 2); // Swap cur and other

			if(query_profiling_enabled && static_depth_draw_gpu_timer->isRunning())
				static_depth_draw_gpu_timer->endTimerQuery();
		}
		//-------------------- End draw static depth textures ----------------

		this->depth_draw_last_num_prog_changes = num_prog_changes;
		this->depth_draw_last_num_face_culling_changes = num_face_culling_changes;
		this->depth_draw_last_num_batches_bound = num_batches_bound;
		this->depth_draw_last_num_vao_binds = num_vao_binds;
		this->depth_draw_last_num_vbo_binds = num_vbo_binds;
		this->depth_draw_last_num_indices_drawn = num_indices_submitted;
		this->num_indices_submitted = 0;


		glDisable(GL_CULL_FACE);

		// Restore clip coord range and depth comparison func
#if !defined(OSX)
		if(use_reverse_z)
		{
			glClipControl(GL_LOWER_LEFT, GL_ZERO_TO_ONE);
			glDepthFunc(GL_GREATER);
		}
#endif

		current_scene->shadow_mapping_frame_num++;

	} // End if(shadow_mapping.nonNull())
}


// Draw background env map if there is one. (or if we are using a non-standard env shader)
void OpenGLEngine::drawBackgroundEnvMap(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	DebugGroup debug_group("drawBackgroundEnvMap()");
	TracyGpuZone("drawBackgroundEnvMap");

	if(this->current_scene->env_ob.nonNull() && this->current_scene->env_ob->materials[0].shader_prog.nonNull())
	{
		if((this->current_scene->env_ob->materials[0].shader_prog.ptr() != this->env_prog.ptr()) || this->current_scene->env_ob->materials[0].albedo_texture.nonNull())
		{
			if(current_scene->render_to_main_render_framebuffer)
			{
				current_scene->main_render_framebuffer->bindForDrawing();
				assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name); // Check main colour renderbuffer is attached at GL_COLOR_ATTACHMENT0.
				current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer, not normal buffer
			}
			else
			{
				if(this->target_frame_buffer)
				{
					this->target_frame_buffer->bindForDrawing();
					this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer, not normal buffer.
				}
				else
					glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer already set already for it.
			}
			
		
			ZoneScopedN("Draw env"); // Tracy profiler
			assertCurrentProgramIsZero();

			glDepthMask(GL_FALSE); // Disable writing to depth buffer.
			// env_vert_shader.glsl sets skybox depth to the exact far plane (0 in reverse-Z, 1 in normal-Z), which equals the cleared depth buffer value.
			// Use GEQUAL/LEQUAL so cleared sky pixels pass while opaque geometry fails and is rejected by Early-Z (strict GREATER/LESS would reject all sky pixels).
			glDepthFunc(use_reverse_z ? GL_GEQUAL : GL_LEQUAL);

			Matrix4f use_proj_mat;
			if(current_scene->camera_type == OpenGLScene::CameraType_Orthographic)
			{
				// Use a perspective transformation for rendering the env sphere, with a narrow field of view, to provide just a hint of texture detail.
				const float w = 0.01f;
				use_proj_mat = frustumMatrix(-w, w, -w, w, 0.5, 100);
			}
			else
				use_proj_mat = proj_matrix;

			const bool program_changed = checkUseProgram(current_scene->env_ob->materials[0].shader_prog.ptr());
			if(program_changed)
				setSharedUniformsForProg(*current_scene->env_ob->materials[0].shader_prog, view_matrix, use_proj_mat);

			// env_vert_shader.glsl takes view_matrix from SharedVertUniforms, but takes its projection matrix from env_proj_matrix, as it differs with an orthographic camera.
			glUniformMatrix4fv(current_scene->env_ob->materials[0].shader_prog->uniform_locations.env_proj_matrix_location, 1, false, use_proj_mat.e);

			// The probe capture variant has the sun and cloud code compiled out, so it has no fbm or cirrus samplers.
			if(current_scene->env_ob->materials[0].shader_prog.ptr() == this->env_prog.ptr())
			{
				if(settings.render_sun_and_clouds)
				{
					assert(getIntUniformVal(*env_prog, this->env_prog->uniform_locations.fbm_tex_location) == FBM_TEXTURE_UNIT_INDEX);
					if(this->cirrus_tex.nonNull())
						assert(getIntUniformVal(*env_prog, this->env_prog->uniform_locations.cirrus_tex_location) == CIRRUS_TEX_TEXTURE_UNIT_INDEX);
				}
			}
			assert(getBoundTexture2D(BLUE_NOISE_TEXTURE_UNIT_INDEX) == blue_noise_tex->texture_handle);
			assert(getBoundTexture2D(FBM_TEXTURE_UNIT_INDEX) == fbm_tex->texture_handle);
			if(this->cirrus_tex.nonNull())
				assert(getBoundTexture2D(CIRRUS_TEX_TEXTURE_UNIT_INDEX) == cirrus_tex->texture_handle);
			if(this->aurora_tex.nonNull())
				assert(getBoundTexture2D(AURORA_TEXTURE_UNIT_INDEX) == aurora_tex->texture_handle);

			bindMeshData(*current_scene->env_ob->mesh_data);
			drawBatch(*current_scene->env_ob, current_scene->env_ob->materials[0], *current_scene->env_ob->materials[0].shader_prog, *current_scene->env_ob->mesh_data, current_scene->env_ob->mesh_data->batches[0], /*batch_index=*/0);
			
			flushDrawCommandsAndUnbindPrograms();

			glDepthFunc(use_reverse_z ? GL_GREATER : GL_LESS); // Restore standard depth func.
			glDepthMask(GL_TRUE); // Re-enable writing to depth buffer.
		}
	}
}


// Draw triangle batches with alpha-blended materials, such as participating media materials (i.e. particles), and fonts.
// These batches will be sorted by distance from camera and drawn in far to near order.
void OpenGLEngine::drawAlphaBlendedObjects(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	DebugGroup debug_group("drawAlphaBlendedObjects()");
	TracyGpuZone("drawAlphaBlendedObjects");

	if(!current_scene->alpha_blended_objects.empty())
	{
		ZoneScopedN("Draw participating media obs"); // Tracy profiler
		assertCurrentProgramIsZero();

		if(current_scene->render_to_main_render_framebuffer)
		{
			current_scene->main_render_framebuffer->bindForDrawing();
			assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name); // Check main colour renderbuffer is attached at GL_COLOR_ATTACHMENT0.
			current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer (not normal buffer)
		}
		else
		{
			if(this->target_frame_buffer)
			{
				this->target_frame_buffer->bindForDrawing();
				this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer, not normal buffer.
			}
			else
				glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer already set already for it.
		}
		

		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDepthMask(GL_FALSE); // Disable writing to depth buffer - we don't want to occlude other transparent objects.

		const Vec4f campos_ws = this->getCameraPositionWS();

		batch_draw_info_dist.resize(0);

		const GLObjectRef* const current_scene_trans_obs = current_scene->alpha_blended_objects.vector.data();
		const size_t current_scene_trans_obs_size        = current_scene->alpha_blended_objects.vector.size();
		for(size_t q=0; q<current_scene_trans_obs_size; ++q)
		{
			// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
			if(q + 16 < current_scene_trans_obs_size)
			{	
				_mm_prefetch((const char*)(&current_scene_trans_obs[q + 16]->aabb_ws), _MM_HINT_T0);
				_mm_prefetch((const char*)(&current_scene_trans_obs[q + 16]->aabb_ws) + 64, _MM_HINT_T0);
			}

			const GLObject* const ob = current_scene_trans_obs[q].ptr();
			if(AABBIntersectsFrustum(current_scene->frustum_clip_planes, current_scene->num_frustum_clip_planes, current_scene->frustum_aabb, ob->aabb_ws))
			{
				const uint32 z = 0; // Just assume we always have one triangle batch (e.g. one material)
				assert(ob->batch_draw_info.size() == 1);

				const GLObjectBatchDrawInfo* const ob_batch_draw_info = ob->batch_draw_info.data();
				{
					const uint32 prog_index_and_flags = ob_batch_draw_info[z].program_index_and_flags;
					const uint32 prog_index_and_face_culling_flag = prog_index_and_flags & ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK;

#ifndef NDEBUG
					const bool face_culling = !ob->materials[ob->getUsedBatches()[z].material_index].simple_double_sided && !ob->materials[ob->getUsedBatches()[z].material_index].fancy_double_sided;
					const uint32 face_culling_bits = face_culling ? ((ob->ob_to_world_matrix_determinant >= 0.f) ? SHIFTED_CULL_BACKFACE_BITS : SHIFTED_CULL_FRONTFACE_BITS) : 0;
					assert(prog_index_and_face_culling_flag == (ob->materials[ob->getUsedBatches()[z].material_index].shader_prog->program_index | face_culling_bits));
					assert(BitUtils::isBitSet(prog_index_and_flags, MATERIAL_ALPHA_BLEND_BITFLAG) == ob->materials[ob->getUsedBatches()[z].material_index].participating_media || ob->materials[ob->getUsedBatches()[z].material_index].alpha_blend);
#endif
					if(BitUtils::areBitsSet(prog_index_and_flags, MATERIAL_ALPHA_BLEND_BITFLAG | PROGRAM_FINISHED_BUILDING_BITFLAG)) // If alpha-blend bit is set, and program has finished building:
					{
						// We want to sort into descending depth order, because we want to draw far objects first.
						// We also want to convert to a uint32.  So convert to uint32 first then negate.
						//const float dist_f = campos_ws.getDist2(ob->aabb_ws.centroid());
						const float dist_f = ob->aabb_ws.distanceToPoint(campos_ws); // This works better for long, thin AABBs like text AABBs
						const uint32 dist_i = bitCast<uint32>(dist_f);
						const uint32 distval = std::numeric_limits<uint32>::max() - dist_i;
						BatchDrawInfoWithDist info(
							prog_index_and_face_culling_flag,
							ob->vao_and_vbo_key,
							distval,
							ob // object ptr
							//(uint32)z // batch_i
						);
						batch_draw_info_dist.push_back(info);
					}
				}
			}
		}

		sortBatchDrawInfoWithDists();

		// Draw sorted batches
		const BatchDrawInfoWithDist* const batch_draw_info_data = batch_draw_info_dist.data();
		const size_t batch_draw_info_size = batch_draw_info_dist.size();
		for(size_t i=0; i<batch_draw_info_size; ++i)
		{
			const BatchDrawInfoWithDist& info = batch_draw_info_data[i];
			const uint32 batch_i = 0;
			const uint32 prog_index = info.ob->batch_draw_info[batch_i].getProgramIndex();
			const bool program_changed = checkUseProgram(prog_index);
			if(program_changed)
			{
				const OpenGLProgram* prog = prog_vector[prog_index].ptr();
			// conPrint("---- Changed to program " + prog->prog_name + " (index " + toString(prog_index) + ") ----");
				setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
			}

			bindMeshData(*info.ob);
			drawBatchWithDenormalisedData(*info.ob, info.ob->batch_draw_info[batch_i], batch_i);
		}

		flushDrawCommandsAndUnbindPrograms();

		glDepthMask(GL_TRUE); // Re-enable writing to depth buffer.
		glDisable(GL_BLEND);

#if !defined(EMSCRIPTEN)
		glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
#endif
	}

	endGPUSection(GPUSection_AlphaBlendedObs);
}


// Returns true if cloud a must be drawn after cloud b, i.e. a is nearer the camera than b.
//
// The two AABBs are disjoint - GaussianSplatRenderer merges any two clouds whose bounds intersect into one cloud,
// precisely so that this holds.  Disjoint AABBs are separated by an axis-aligned plane on at least one of x, y and z,
// and a ray from the camera crosses that plane at most once, so every intersection with the cloud on the camera's side
// of it comes before every intersection with the cloud on the far side.  That makes the ordering exact, even where the
// two clouds overlap in screen space, which distance-to-AABB ordering does not guarantee.
//
// The gap midpoint is used as the separating plane.  Any plane in the gap is equally valid: when the camera lies
// between the two boxes on the separating axis, no ray can hit both clouds, so either answer is correct.
static inline bool splatCloudIsNearer(const js::AABBox& a, const js::AABBox& b, const Vec4f& campos_ws)
{
	// The axis loop order is fixed, so both directions of a pair select the same separating axis and give opposite
	// answers.  Without that the relation wouldn't be antisymmetric, and a sort over it would be nonsense.
	for(int axis=0; axis<3; ++axis)
	{
		if(a.max_[axis] < b.min_[axis]) // a is on the low side of the gap:
			return campos_ws[axis] < (a.max_[axis] + b.min_[axis]) * 0.5f;
		if(b.max_[axis] < a.min_[axis]) // b is on the low side of the gap:
			return campos_ws[axis] > (b.max_[axis] + a.min_[axis]) * 0.5f;
	}
	return false; // The AABBs overlap, so the clouds should have been merged.  Any answer is as good as any other.
}


// Orders clouds[0, num) far-to-near directly from the pairwise test above, by insertion sort.
//
// Best-effort, and used only where orderSplatCloudsBackToFront() has no separating plane to partition on at all - an
// arrangement with no gap on any axis, where the clouds interlock and a correct order may well not exist.  Sorting on
// splatCloudIsNearer() is not sound in general, since that relation can hold cycles; see the comment there.
//
// Insertion sort rather than std::sort because a cyclic relation breaks std::sort's comparator contract and lets it run
// off the ends of the array.  Insertion sort just returns a wrong order, which for these arrangements is the best
// available anyway.
static void insertionSortSplatClouds(const GLObject** clouds, size_t num, const Vec4f& campos_ws)
{
	for(size_t i=1; i<num; ++i)
	{
		const GLObject* const ob = clouds[i];

		size_t j = i;
		while(j > 0 && splatCloudIsNearer(clouds[j-1]->aabb_ws, ob->aabb_ws, campos_ws)) // While the cloud to the left is nearer, so belongs after ob:
		{
			clouds[j] = clouds[j-1];
			--j;
		}
		clouds[j] = ob;
	}
}


/*
Looks for an axis-aligned plane that separates clouds[0, num) into two non-empty groups with no cloud straddling it.

A straddler has to be excluded, not just assigned to a side.  A cloud straddling the plane and a cloud wholly beyond it
are still disjoint, so they are separated on *some* axis - but not necessarily on this one, and when it's another axis
that separates them the plane says nothing about their order.  Two clouds side by side in y, both spanning the plane's x
range, are the case: the camera's y decides which is nearer, and any order the x plane imposes is wrong half the time.

Requiring an empty gap removes that: every cloud below the plane is then below every cloud above it on this axis, which
is exactly the separation splatCloudIsNearer() tests, applied to two whole groups at once.

No attempt is made to balance the two groups.  A lopsided split still makes progress, and the plane starts at the middle
of the range's extent, so the recursion depth follows how far apart the clouds are rather than how many there are.  It
takes exponentially clustered clouds to peel one off at a time.

Returns the axis, with the plane position in plane_out, or -1 if no axis has a gap.  Doesn't touch the array.
*/
static int findSplatCloudSplitPlane(const GLObject* const * clouds, size_t num, float& plane_out)
{
	for(int axis=0; axis<3; ++axis)
	{
		float extent_min = std::numeric_limits<float>::infinity();
		float extent_max = -std::numeric_limits<float>::infinity();
		for(size_t i=0; i<num; ++i)
		{
			extent_min = myMin(extent_min, clouds[i]->aabb_ws.min_[axis]);
			extent_max = myMax(extent_max, clouds[i]->aabb_ws.max_[axis]);
		}
		const float mid = (extent_min + extent_max) * 0.5f;

		// Walk the plane up the axis from the middle of the extent, and then down from it.  Both directions are needed:
		// one wide cloud covering the middle pushes the plane off the end of the axis, past gaps that lie the other way.
		for(int dir=0; dir<2; ++dir)
		{
			float c = mid;

			// A cloud spanning c can't be put on either side, so move c past every cloud that spans it and look again.
			// A spanning cloud covers everything between c's old and new positions, so no gap is stepped over.  c moves
			// strictly one way, so this walks off the end of the axis and stops; the cap just bounds the number of small
			// steps it can take on the way.
			for(int iter=0; iter<8; ++iter)
			{
				float lo_max = -std::numeric_limits<float>::infinity(); // Highest upper bound among the clouds below c.
				float hi_min = std::numeric_limits<float>::infinity();  // Lowest lower bound among the clouds above c.
				float span_min = std::numeric_limits<float>::infinity();
				float span_max = -std::numeric_limits<float>::infinity();
				bool any_below = false, any_above = false, any_spanning = false;
				for(size_t i=0; i<num; ++i)
				{
					const js::AABBox& aabb = clouds[i]->aabb_ws;
					if(aabb.max_[axis] <= c)
					{
						lo_max = myMax(lo_max, aabb.max_[axis]);
						any_below = true;
					}
					else if(aabb.min_[axis] >= c)
					{
						hi_min = myMin(hi_min, aabb.min_[axis]);
						any_above = true;
					}
					else
					{
						span_min = myMin(span_min, aabb.min_[axis]);
						span_max = myMax(span_max, aabb.max_[axis]);
						any_spanning = true;
					}
				}

				if(any_spanning)
				{
					c = (dir == 0) ? span_max : span_min; // Everything that spanned c is now entirely on one side of it.
					continue;
				}

				// Both groups have to be non-empty - a plane with everything on one side of it isn't a split, and would
				// hand orderSplatClouds() back the range it started with.  The gap also has to be open rather than just
				// touching: splatCloudIsNearer() treats two clouds as separated only when one's upper bound is strictly
				// below the other's lower bound, and the partition needs a plane strictly inside the gap to classify on.
				if(any_below && any_above && lo_max < hi_min)
				{
					plane_out = (lo_max + hi_min) * 0.5f;
					return axis;
				}

				break; // The plane has run off the end of the clouds, or the two groups touch exactly.  Try the other direction, then the next axis.
			}
		}
	}

	return -1; // Every axis has the clouds' projections forming one connected run - a pinwheel arrangement, or just a cloud spanning the others.
}


/*
Permutes clouds[0, num_clouds) into back-to-front draw order.

The clouds' AABBs are pairwise disjoint (GaussianSplatRenderer merges any that aren't), so splatCloudIsNearer() answers
every pair and sorting on it would do.  Testing every pair is O(n^2); this instead partitions, which is the same move a
k-d tree makes.

A plane with no cloud straddling it splits the set into a near group and a far group in one test against the camera
position - every cloud on the camera's side of the plane is nearer than every cloud beyond it, because a ray crosses the
plane at most once.  So the two groups can be laid down as blocks and then ordered independently.  Finding a plane and
partitioning on it are both a linear pass over the range, so a level of the recursion costs O(n) regardless of how the
split falls, and the whole thing is O(n log n) for clouds spread over a world.

Note that this does not reproduce the order sorting on splatCloudIsNearer() would give, and doesn't need to.  Where the
camera lies between two clouds no ray hits both, so their relative order is unobservable; splatCloudIsNearer() still
returns an answer for such a pair and the partitioning is free to contradict it.  Both orders composite identically.

That is also why the recursion runs all the way down to single clouds rather than stopping at some short length and
sorting the rest pairwise, which looks like an easy win and is not.  splatCloudIsNearer()'s answers on the unobservable
pairs are arbitrary, and arbitrary answers form cycles: a run of a dozen clouds with a perfectly good draw order can
have a cyclic "is nearer" relation, and sorting on it then produces an order that violates one of the pairs that *is*
observable.  Partitioning never does that, because it only ever orders two groups that a plane separates.  A leaf cutoff
of 12 was measurably wrong on ~2% of random cloud sets before it was removed.

Everything happens in place: each range is permuted within its own bounds, so ranges are independent and the order they
come off the stack doesn't matter.

range_stack is working space, passed in so that the per-frame call doesn't allocate.
*/
void orderSplatCloudsBackToFront(const GLObject** clouds, size_t num_clouds, const Vec4f& campos_ws, js::Vector<SplatCloudRange, 16>& range_stack)
{
	range_stack.resize(0);
	range_stack.push_back(SplatCloudRange(0, (uint32)num_clouds));

	while(!range_stack.empty())
	{
		const SplatCloudRange range = range_stack.back();
		range_stack.pop_back();

		const size_t num = range.end - range.begin;
		if(num <= 1)
			continue;

		float plane;
		const int axis = findSplatCloudSplitPlane(clouds + range.begin, num, plane);
		if(axis < 0) // No plane separates this run, so fall back to the pairwise sort for it.  Rare - see findSplatCloudSplitPlane().
		{
			insertionSortSplatClouds(clouds + range.begin, num, campos_ws);
			continue;
		}

		// Move the far group to the front of the range.  It's the group on the far side of the plane from the camera:
		// the near group has to be drawn over it.
		const bool cam_below_plane = campos_ws[axis] < plane;
		const GLObject** const split = std::partition(clouds + range.begin, clouds + range.end,
			[axis, plane, cam_below_plane](const GLObject* ob) { return (ob->aabb_ws.min_[axis] > plane) == cam_below_plane; });

		// The plane lies in an open gap with clouds on both sides of it, so neither group is empty.  If one ever were,
		// this would push back the range it was handed and spin.
		assert(split > clouds + range.begin && split < clouds + range.end);

		range_stack.push_back(SplatCloudRange(range.begin, (uint32)(split - clouds)));
		range_stack.push_back(SplatCloudRange((uint32)(split - clouds), range.end));
	}
}


/*
Draws Gaussian splat clouds, back-to-front.

This is a separate pass from drawAlphaBlendedObjects() because splat clouds need an exact ordering against each other,
which the distance-to-AABB key that pass sorts on doesn't provide (see splatCloudIsNearer() above).  Every cloud uses
the same shader program, so the program bind and shared uniforms are hoisted out of the draw loop, and the
per-batch program dispatch that drawAlphaBlendedObjects() needs isn't required here.

The cost of a separate pass is that clouds are ordered as a block against other transparent geometry rather than
interleaved with it: this pass runs first, so glass, water, particles and text all composite over the splats.  That is
the right way round for splat captures, which are environment content.

The splats are blended into an accumulation buffer of their own, which resolveSplatAccumBuffer() then composites onto
the main colour buffer.  The extra buffer is what lets the splats blend in the display-referred sRGB space they were
fitted in while the rest of the frame stays linear - see gaussian_splat_frag_shader.glsl for why that space is not
optional.
*/
void OpenGLEngine::drawSplatClouds(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	DebugGroup debug_group("drawSplatClouds()");
	TracyGpuZone("drawSplatClouds");

	last_num_splat_clouds_drawn = 0;
	last_num_splats_drawn = 0;

	if(current_scene->splat_cloud_objects.empty())
		return;

	// Return if splat programs have not finished building yet.
	if(splat_renderer->getShaderProgram().isNull() || !splat_renderer->getShaderProgram()->isBuilt() || !splat_renderer->getResolveProgram()->isBuilt())
		return;

	ZoneScopedN("Draw splat clouds"); // Tracy profiler
	assertCurrentProgramIsZero();

	// Frustum-cull first: the ordering pass below only has to handle the clouds actually drawn.
	visible_splat_clouds.resize(0);
	{
		const GLObjectRef* const clouds = current_scene->splat_cloud_objects.vector.data();
		const size_t clouds_size        = current_scene->splat_cloud_objects.vector.size();
		for(size_t q=0; q<clouds_size; ++q)
		{
			const GLObject* const ob = clouds[q].ptr();
			if(ob->num_instances_to_draw > 0 && // A cloud with no splats left in it still sits in the scene - see GaussianSplatRenderer::removeAllObjects().
				AABBIntersectsFrustum(current_scene->frustum_clip_planes, current_scene->num_frustum_clip_planes, current_scene->frustum_aabb, ob->aabb_ws))
			{
				assert(ob->batch_draw_info.size() == 1);
				visible_splat_clouds.push_back(ob);
			}
		}
	}

	const size_t num_visible = visible_splat_clouds.size();
	if(num_visible == 0)
		return;

	last_num_splat_clouds_drawn = num_visible;
	for(size_t i=0; i<num_visible; ++i)
		last_num_splats_drawn += (uint64)visible_splat_clouds[i]->num_instances_to_draw;

	const Vec4f campos_ws = this->getCameraPositionWS();

	// Order the clouds far-to-near.
	//
	// Cycles in the "is nearer" relation are possible in principle (A and B separated on x, B and C on y, C and A on z,
	// with the camera placed so that all three orders flip), and no order satisfies every pair when there is one.  They
	// only produce a visible artifact if every cloud in the cycle overlaps the others in screen space at the same time,
	// so whatever order the pass below happens to settle on for them is left alone.
	orderSplatCloudsBackToFront(visible_splat_clouds.data(), num_visible, campos_ws, splat_cloud_range_stack);

	// Splats blend into an accumulation buffer of their own rather than straight onto the main colour buffer, so that
	// the blend runs in the display-referred sRGB space they were fitted in and the engine's display transform can be
	// inverted once afterwards instead of per splat - see gaussian_splat_frag_shader.glsl for why that matters.  The
	// accumulation buffer takes the place of the main colour buffer on main_render_framebuffer, which is what gives it
	// the scene's depth buffer to test against, at a matching sample count.
	//
	// Without the main render framebuffer there's no attachment to swap and no depth renderbuffer we could attach
	// alongside our own colour buffer, so splats blend straight into the target instead.  Nothing tone maps that target,
	// so its contents are display-referred as well, and the splats' authored colours are already the values to write.
	const bool use_accum_buffer = allocSplatAccumBuffersIfNeeded();
	if(use_accum_buffer)
	{
		assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name);
		current_scene->main_render_framebuffer->attachRenderBufferAndBindForDrawing(*current_scene->splat_accum_renderbuffer, GL_COLOR_ATTACHMENT0); // Replaces the colour buffer as GL_COLOR_ATTACHMENT0.  Restored in resolveSplatAccumBuffer().
		current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to the accumulation buffer (not the normal buffer).
		current_scene->main_render_framebuffer->clearFloatColourBuffer(/*drawbuffer=*/0, Colour3f(0.f), /*alpha=*/0.f);
	}
	else
	{
		if(this->target_frame_buffer)
		{
			this->target_frame_buffer->bindForDrawing();
			this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0);
		}
		else
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer set already for it.
	}

	glEnable(GL_BLEND);
	glBlendFunc(/*source factor=*/GL_ONE, /*destination factor=*/GL_ONE_MINUS_SRC_ALPHA); // The splat shader outputs colour premultiplied by alpha.
	glDepthMask(GL_FALSE); // Disable writing to depth buffer - splats must not occlude each other or other transparent objects.

	for(size_t i=0; i<num_visible; ++i)
	{
		const GLObject* const ob = visible_splat_clouds[i];
		const uint32 batch_i = 0;
		const bool program_changed = checkUseProgram(ob->batch_draw_info[batch_i].getProgramIndex());
		if(program_changed) // Only true on the first cloud drawn: every splat cloud shares one program.
			setSharedUniformsForProg(*prog_vector[ob->batch_draw_info[batch_i].getProgramIndex()].ptr(), view_matrix, proj_matrix);

		bindMeshData(*ob);
		drawBatchWithDenormalisedData(*ob, ob->batch_draw_info[batch_i], batch_i);
	}

	flushDrawCommandsAndUnbindPrograms();

	glDepthMask(GL_TRUE); // Re-enable writing to depth buffer.
	glDisable(GL_BLEND);

	if(use_accum_buffer)
		resolveSplatAccumBuffer();

	endGPUSection(GPUSection_SplatClouds);
}


/*
Draws the particles of every registered emitter.  ParticleRenderer::think(), earlier in draw(), has already advanced
them, so this only sets up the target and the blend state and hands over.

Particles don't write depth, and get no ordering pass of the kind splat clouds get - see the comment on
ParticleEmitterSettings::additive for what that costs.  What does have to be right is the depth test against the scene,
which is what makes geometry occlude the particles behind it.
*/
void OpenGLEngine::drawParticles(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	if(particle_renderer->numEmitters() == 0)
		return;

	DebugGroup debug_group("drawParticles()");
	TracyGpuZone("drawParticles");
	assertCurrentProgramIsZero();

	if(current_scene->render_to_main_render_framebuffer)
	{
		current_scene->main_render_framebuffer->bindForDrawing();
		current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to the colour buffer: the particle shader has nothing to say about surface normals.
	}
	else
	{
		if(this->target_frame_buffer)
		{
			this->target_frame_buffer->bindForDrawing();
			this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0);
		}
		else
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer set already for it.
	}

	glEnable(GL_BLEND); // The blend function itself is set by ParticleRenderer::draw().
	glDepthMask(GL_FALSE); // Don't write depth - particles must not occlude each other or anything drawn after them.
	glDisable(GL_CULL_FACE); // The billboard quads face the camera, but their winding depends on the projection, so cull neither side.

	particle_renderer->draw(view_matrix, proj_matrix);

	VAO::unbind(); // ParticleRenderer::draw() may have bound VAOs of its own, or returned early (e.g. while its shaders are compiling) leaving the previous binding, so make the binding match current_bound_VAO.
	current_bound_VAO = NULL;

	glDepthMask(GL_TRUE); // Re-enable writing to depth buffer.
	glDisable(GL_BLEND);
}


// Allocates the buffer splat clouds blend into, and the texture the MSAA samples in it are resolved down to.
// Returns false if the accumulation buffer can't be used for the current scene, in which case splats are blended
// directly into whatever is being drawn to - see drawSplatClouds().
bool OpenGLEngine::allocSplatAccumBuffersIfNeeded()
{
	if(!current_scene->render_to_main_render_framebuffer || current_scene->main_colour_renderbuffer.isNull())
		return false;

	// Match the main colour buffer exactly: the two are swapped on the same framebuffer, so they have to agree with its
	// depth attachment on size and sample count, and glBlitFramebuffer requires matching sizes as well.
	const size_t xres      = current_scene->main_colour_renderbuffer->xRes();
	const size_t yres      = current_scene->main_colour_renderbuffer->yRes();
	const int msaa_samples = current_scene->main_colour_renderbuffer->MSAASamples();

	if(current_scene->splat_accum_renderbuffer.nonNull() &&
		current_scene->splat_accum_renderbuffer->xRes() == xres &&
		current_scene->splat_accum_renderbuffer->yRes() == yres &&
		current_scene->splat_accum_renderbuffer->MSAASamples() == msaa_samples)
		return true; // Already allocated at the right size.

	// RGBA rather than the main colour buffer's format, which has no alpha channel on desktop: the resolve pass needs
	// the accumulated coverage as well as the accumulated colour.
	const OpenGLTextureFormat splat_accum_format = OpenGLTextureFormat::Format_RGBA_Linear_Half;

	// Free any existing buffers first, to reduce max mem usage.
	current_scene->splat_accum_copy_texture = NULL;
	current_scene->splat_accum_renderbuffer = NULL;

	conPrint("Allocating splat accumulation buffer with width " + toString(xres) + " and height " + toString(yres) + ", MSAA samples " + toString(msaa_samples));

	current_scene->splat_accum_renderbuffer = new RenderBuffer(xres, yres, msaa_samples, splat_accum_format);

	current_scene->splat_accum_copy_texture = new OpenGLTexture(xres, yres, this,
		ArrayRef<uint8>(), // data
		splat_accum_format,
		OpenGLTexture::Filtering_Nearest,
		OpenGLTexture::Wrapping_Clamp,
		false, // has_mipmaps
		/*MSAA_samples=*/1
	);

	return true;
}


/*
Composites the accumulation buffer the splats were blended into onto the main colour buffer, with the engine's display
transform inverted once over the finished blend.

The MSAA samples are resolved by the blit, i.e. before the divide by coverage in the resolve shader.  That is the right
order: the samples hold premultiplied colour and coverage, so averaging them and then dividing weights each sample by
how much of it the splats actually covered, whereas dividing per-sample first would weight a barely covered sample the
same as a fully covered one.
*/
void OpenGLEngine::resolveSplatAccumBuffer()
{
	DebugGroup debug_group("resolveSplatAccumBuffer()");
	TracyGpuZone("resolveSplatAccumBuffer");

	assert(current_scene->splat_accum_renderbuffer.nonNull() && current_scene->splat_accum_copy_texture.nonNull());

	//----------------------- Copy the accumulation renderbuffer to splat_accum_copy_texture, so it can be read -----------------------
	current_scene->main_render_copy_framebuffer->attachTexture(*current_scene->splat_accum_copy_texture, GL_COLOR_ATTACHMENT0);

	blitFrameBuffer(/*src_framebuffer=*/*current_scene->main_render_framebuffer, /*dest_framebuffer=*/*current_scene->main_render_copy_framebuffer,
		/*num_buffers_to_copy=*/1, // Just the accumulation buffer, which drawSplatClouds() attached at GL_COLOR_ATTACHMENT0.
		/*copy_buf0_colour=*/true, /*copy_buf0_depth=*/false);

	// Restore the attachments both framebuffers had before this pass.
	current_scene->main_render_framebuffer->attachRenderBuffer(*current_scene->main_colour_renderbuffer, GL_COLOR_ATTACHMENT0);
	current_scene->main_render_copy_framebuffer->attachTexture(*current_scene->main_colour_copy_texture, GL_COLOR_ATTACHMENT0);

	//----------------------- Composite onto the main colour buffer -----------------------
	current_scene->main_render_framebuffer->bindForDrawing();
	current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer (not normal buffer)

	glDepthMask(GL_FALSE); // Don't write to z-buffer: the splats were depth tested as they were drawn, this is just a composite.
	glDisable(GL_DEPTH_TEST); // Don't depth test
	glEnable(GL_BLEND);
	glBlendFunc(/*source factor=*/GL_ONE, /*destination factor=*/GL_ONE_MINUS_SRC_ALPHA); // The resolve shader outputs colour premultiplied by the accumulated coverage.

	const Reference<OpenGLProgram>& resolve_prog = splat_renderer->getResolveProgram();
	assert(resolve_prog.nonNull()); // Non-null since a cloud was drawn, which means GaussianSplatRenderer built its shaders.
	resolve_prog->useProgram();
	bindMeshData(*unit_quad_meshdata);

	bindTextureUnitToSampler(*current_scene->splat_accum_copy_texture, /*texture_unit_index=*/0, /*sampler_uniform_location=*/resolve_prog->albedo_texture_loc);

	//----------------------- Draw the quad -----------------------
	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), unit_quad_meshdata->vbo_handle.base_vertex);

	//----------------------- Cleanup -----------------------
	OpenGLProgram::useNoPrograms();

	// Unbind the texture from its texture unit.  Otherwise we get errors in Chrome: "GL_INVALID_OPERATION: Feedback loop formed between Framebuffer and active Texture."
	unbindTextureFromTextureUnit(*current_scene->splat_accum_copy_texture, /*texture_unit_index=*/0);

	glDisable(GL_BLEND);
	glEnable(GL_DEPTH_TEST);
	glDepthMask(GL_TRUE); // Restore writing to z-buffer.
}


void OpenGLEngine::drawDecals(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	DebugGroup debug_group("drawDecals()");
	TracyGpuZone("drawDecals");

	this->last_num_decal_batches_drawn = 0;

	// We will need to copy the depth buffer and normal buffer again, to capture the results of drawing the water.
	if(!current_scene->decal_objects.empty() && current_scene->render_to_main_render_framebuffer)
	{
		assertCurrentProgramIsZero();

		ZoneScopedN("Draw decal obs"); // Tracy profiler

		//Timer timer;
		temp_batch_draw_info.resize(0);

		{
			const Planef* frustum_clip_planes = current_scene->frustum_clip_planes;
			const int num_frustum_clip_planes = current_scene->num_frustum_clip_planes;
			const js::AABBox frustum_aabb = current_scene->frustum_aabb;
			const GLObjectRef* const current_decal_obs = current_scene->decal_objects.vector.data();
			const size_t current_decal_obs_size        = current_scene->decal_objects.vector.size();
			for(size_t i=0; i<current_decal_obs_size; ++i)
			{
				// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
				if(i + 16 < current_decal_obs_size)
				{	
					_mm_prefetch((const char*)(&current_decal_obs[i + 16]->aabb_ws), _MM_HINT_T0);
					_mm_prefetch((const char*)(&current_decal_obs[i + 16]->aabb_ws) + 64, _MM_HINT_T0);
				}

				const GLObject* const ob = current_decal_obs[i].ptr();
				if(AABBIntersectsFrustum(frustum_clip_planes, num_frustum_clip_planes, frustum_aabb, ob->aabb_ws))
				{
					const size_t ob_batch_draw_info_size                  = ob->batch_draw_info.size();
					const GLObjectBatchDrawInfo* const ob_batch_draw_info = ob->batch_draw_info.data();
					for(uint32 z = 0; z < ob_batch_draw_info_size; ++z)
					{
						const uint32 prog_index_and_flags = ob_batch_draw_info[z].program_index_and_flags;
						const uint32 prog_index_and_face_culling_flag = prog_index_and_flags & ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK;

#ifndef NDEBUG
						const bool face_culling = !ob->materials[ob->getUsedBatches()[z].material_index].simple_double_sided && !ob->materials[ob->getUsedBatches()[z].material_index].fancy_double_sided;
						const uint32 face_culling_bits = face_culling ? ((ob->ob_to_world_matrix_determinant >= 0.f) ? SHIFTED_CULL_BACKFACE_BITS : SHIFTED_CULL_FRONTFACE_BITS) : 0;
						assert(prog_index_and_face_culling_flag == (ob->materials[ob->getUsedBatches()[z].material_index].shader_prog->program_index | face_culling_bits));
						assert(BitUtils::isBitSet(prog_index_and_flags, MATERIAL_TRANSPARENT_BITFLAG) == ob->materials[ob->getUsedBatches()[z].material_index].transparent);

						// Check the denormalised vao_and_vbo_key is correct
						const uint32 vao_id = ob->mesh_data->vao_data_index;
						const uint32 vbo_id = (uint32)ob->mesh_data->vbo_handle.vbo_id;
						const uint32 indices_vbo_id = (uint32)ob->mesh_data->indices_vbo_handle.vbo_id;
						const uint32 index_type_bits = ob->mesh_data->index_type_bits;
						assert(ob->vao_and_vbo_key == makeVAOAndVBOKey(vao_id, vbo_id, indices_vbo_id, index_type_bits));
#endif
						// Draw primitives for the given material
						//if((prog_index_and_flags & (MATERIAL_TRANSPARENT_BITFLAG | MATERIAL_WATER_BITFLAG)) == 0) // NOTE: check for decal bitflag? or just assume all decal object materials are decals.
						if(BitUtils::areBitsSet(prog_index_and_flags, MATERIAL_DECAL_BITFLAG | PROGRAM_FINISHED_BUILDING_BITFLAG)) // If decal bit is set and program is finished building:
						{
							BatchDrawInfo info(
								prog_index_and_face_culling_flag,
								ob->vao_and_vbo_key,
								ob, // object ptr
								(uint32)z // batch_i
							);
							temp_batch_draw_info.push_back(info);
						}
					}
				}
			} // End for each object in scene
		}
		//conPrint("Draw opaque make batch loop took " + timer.elapsedStringNSigFigs(4));

		if(temp_batch_draw_info.nonEmpty()) // Only do buffer copying if we have some decals to draw.
		{
			if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && decal_copy_buffers_timer->isIdle())
				decal_copy_buffers_timer->beginTimerQuery();

			blitFrameBuffer(/*src_framebuffer=*/*current_scene->main_render_framebuffer, /*dest_framebuffer=*/*current_scene->main_render_copy_framebuffer, 
				/*num_buffers_to_copy=*/2, // Copy normals buffer (and depth if not already up to date)
				/*copy_buf0_colour=*/false, // Just need depth, not colour
				/*copy_buf0_depth=*/!main_depth_copy_up_to_date);
			main_depth_copy_up_to_date = true; // drawDecals() runs with glDepthMask(GL_FALSE), so main_depth_copy_texture remains valid afterwards.

			// Stop timer
			if(query_profiling_enabled && decal_copy_buffers_timer->isRunning())
				decal_copy_buffers_timer->endTimerQuery();



			// Restore main render buffer binding
			current_scene->main_render_framebuffer->bindForDrawing();
			assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name);
			current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Only write to colour buffer for decal shader (don't write to normal buffer).




			glEnable(GL_BLEND);
			glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);

			glDepthMask(GL_FALSE); // Disable writing to depth buffer, or nearby decals will occlude each other.


			sortBatchDrawInfos();


			// Draw sorted batches
			uint32 current_prog_index_and_face_culling = SHIFTED_CULL_BACKFACE_BITS | 1000000;
			glEnable(GL_CULL_FACE);
			glCullFace(GL_BACK);

#if !defined(EMSCRIPTEN)
			if(draw_wireframes)
				glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
#endif

			//Timer timer3;
			const BatchDrawInfo* const batch_draw_info_data = temp_batch_draw_info.data();
			const size_t batch_draw_info_size = temp_batch_draw_info.size();
			for(size_t i=0; i<batch_draw_info_size; ++i)
			{
				const BatchDrawInfo& info = batch_draw_info_data[i];
				const uint32 prog_index_and_face_culling = info.ob->batch_draw_info[info.batch_i].getProgramIndexAndFaceCulling();
				if(prog_index_and_face_culling != current_prog_index_and_face_culling)
				{
					ZoneScopedN("changing prog"); // Tracy profiler

					if(use_multi_draw_indirect)
						submitBufferedDrawCommands(); // Flush existing draw commands

					const uint32 face_culling      = prog_index_and_face_culling         & ISOLATE_FACE_CULLING_MASK;
					const uint32 prev_face_culling = current_prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK;
					if(face_culling != prev_face_culling)
					{
						setFaceCulling(face_culling);
					}

					const uint32 prog_index = prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK;
					if(prog_index != (current_prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK)) // If prog index changed:
					{
						const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();
						// conPrint("---- Changed to program " + prog->prog_name + " (index " + toString(prog_index) + ") ----");
						prog->useProgram();
						current_bound_prog = prog;
						current_bound_prog_index = prog_index;
						current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.
						setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
						num_prog_changes++;
					}

					current_prog_index_and_face_culling = prog_index_and_face_culling;
				}

				bindMeshData(*info.ob);

				drawBatchWithDenormalisedData(*info.ob, info.ob->batch_draw_info[info.batch_i], info.batch_i);
			}

			flushDrawCommandsAndUnbindPrograms();

			glDisable(GL_CULL_FACE); // Restore
			glDisable(GL_BLEND); // Restore

			glDepthMask(GL_TRUE); // Restore writing to depth buffer.

#if !defined(EMSCRIPTEN)
			if(draw_wireframes)
				glPolygonMode(GL_FRONT_AND_BACK, GL_FILL); // Restore normal fill mode
#endif

			// main_render_copy_framebuffer->discardContents(GL_DEPTH_ATTACHMENT, GL_DEPTH_ATTACHMENT);
			// main_render_framebuffer->bindForDrawing(); // Restore framebuffer binding
		}

		this->last_num_decal_batches_drawn = (uint32)temp_batch_draw_info.size();
		//conPrint("Draw decal batches took " + timer3.elapsedStringNSigFigs(4) + " for " + toString(num_batches_bound) + " batches");
	}

	endGPUSection(GPUSection_Decals);
}


void OpenGLEngine::drawWaterObjects(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	DebugGroup debug_group("drawWaterObjects()");
	TracyGpuZone("drawWaterObjects");

	if(current_scene->draw_water && !current_scene->water_objects.empty())
	{
		ZoneScopedN("Draw water obs"); // Tracy profiler

		temp_batch_draw_info.reserve(current_scene->water_objects.size());
		temp_batch_draw_info.resize(0);

		{
			ZoneScopedN("frustum culling"); // Tracy profiler

			const Planef* frustum_clip_planes = current_scene->frustum_clip_planes;
			const int num_frustum_clip_planes = current_scene->num_frustum_clip_planes;
			const js::AABBox frustum_aabb = current_scene->frustum_aabb;
			const GLObjectRef* const water_obs = current_scene->water_objects.vector.data();
			const size_t water_obs_size        = current_scene->water_objects.vector.size();
			for(size_t i=0; i<water_obs_size; ++i)
			{
				if(i + 16 < water_obs_size)
				{	
					_mm_prefetch((const char*)(&water_obs[i + 16]->aabb_ws), _MM_HINT_T0);
					_mm_prefetch((const char*)(&water_obs[i + 16]->aabb_ws) + 64, _MM_HINT_T0);
				}

				const GLObject* const ob = water_obs[i].ptr();
				if(AABBIntersectsFrustum(frustum_clip_planes, num_frustum_clip_planes, frustum_aabb, ob->aabb_ws))
				{
					const size_t ob_batch_draw_info_size                  = ob->batch_draw_info.size();
					const GLObjectBatchDrawInfo* const ob_batch_draw_info = ob->batch_draw_info.data();
					for(uint32 z = 0; z < ob_batch_draw_info_size; ++z)
					{
						const uint32 prog_index_and_flags = ob_batch_draw_info[z].program_index_and_flags;
						const uint32 prog_index_and_face_culling_flag = prog_index_and_flags & ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK;

#ifndef NDEBUG
						const bool face_culling = !ob->materials[ob->getUsedBatches()[z].material_index].simple_double_sided && !ob->materials[ob->getUsedBatches()[z].material_index].fancy_double_sided;
						const uint32 face_culling_bits = face_culling ? ((ob->ob_to_world_matrix_determinant >= 0.f) ? SHIFTED_CULL_BACKFACE_BITS : SHIFTED_CULL_FRONTFACE_BITS) : 0;
						assert(prog_index_and_face_culling_flag == (ob->materials[ob->getUsedBatches()[z].material_index].shader_prog->program_index | face_culling_bits));
						assert(BitUtils::isBitSet(prog_index_and_flags, MATERIAL_WATER_BITFLAG) == ob->materials[ob->getUsedBatches()[z].material_index].water);

						// Check the denormalised vao_and_vbo_key is correct
						const uint32 vao_id = ob->mesh_data->vao_data_index;
						const uint32 vbo_id = (uint32)ob->mesh_data->vbo_handle.vbo_id;
						const uint32 indices_vbo_id = (uint32)ob->mesh_data->indices_vbo_handle.vbo_id;
						const uint32 index_type_bits = ob->mesh_data->index_type_bits;
						assert(ob->vao_and_vbo_key == makeVAOAndVBOKey(vao_id, vbo_id, indices_vbo_id, index_type_bits));
#endif
						// Draw primitives for the given material
						if(BitUtils::areBitsSet(prog_index_and_flags, MATERIAL_WATER_BITFLAG | PROGRAM_FINISHED_BUILDING_BITFLAG)) // If water bit is set and program is finished building:
						{
							BatchDrawInfo info(
								prog_index_and_face_culling_flag,
								ob->vao_and_vbo_key,
								ob, // object ptr
								(uint32)z // batch_i
							);
							temp_batch_draw_info.push_back(info);
						}
					}
				}
			} // End for each object in scene
		}

		if(temp_batch_draw_info.nonEmpty()) // Only copy buffers and draw if at least one water batch is in the frustum.
		{
			if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && draw_water_gpu_timer->isIdle())
				draw_water_gpu_timer->beginTimerQuery();

			if(current_scene->render_to_main_render_framebuffer)
			{
				assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name);
				assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT1) == current_scene->main_normal_renderbuffer->buffer_name);
				assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_DEPTH_ATTACHMENT)  == current_scene->main_depth_renderbuffer->buffer_name);

				assert(current_scene->main_render_copy_framebuffer->getAttachedTextureName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_copy_texture->texture_handle);
				assert(current_scene->main_render_copy_framebuffer->getAttachedTextureName(GL_COLOR_ATTACHMENT1) == current_scene->main_normal_copy_texture->texture_handle);
				assert(current_scene->main_render_copy_framebuffer->getAttachedTextureName(GL_DEPTH_ATTACHMENT)  == current_scene->main_depth_copy_texture->texture_handle);

				// Copy colour and depth from main render framebuffer to main render copy framebuffer.
				// The normal buffer isn't copied: the water shader doesn't read it, and drawDecals() copies it again after the water is drawn.
				blitFrameBuffer(/*src_framebuffer=*/*current_scene->main_render_framebuffer, /*dest_framebuffer=*/*current_scene->main_render_copy_framebuffer,
					/*num_buffers_to_copy=*/1,
					/*copy_buf0_colour=*/true, /*copy_buf0_depth=*/!main_depth_copy_up_to_date);

				// Restore main render buffer binding for drawing
				current_scene->main_render_framebuffer->bindForDrawing();
				assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name);
				assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT1) == current_scene->main_normal_renderbuffer->buffer_name);
			
				// Draw to all colour buffers: colour and normal buffer.
				current_scene->main_render_framebuffer->setTwoDrawBuffers(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1);
			}
			else
			{
				if(this->target_frame_buffer)
				{
					this->target_frame_buffer->bindForDrawing();
					this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer, not normal buffer.
				}
				else
					glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer already set already for it.
			}

			glDepthMask(GL_TRUE);

			sortBatchDrawInfos();

			// Draw sorted batches
#if !defined(EMSCRIPTEN)
			if(draw_wireframes)
				glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
#endif

			const BatchDrawInfo* const batch_draw_info_data = temp_batch_draw_info.data();
			const size_t batch_draw_info_size = temp_batch_draw_info.size();
			for(size_t i=0; i<batch_draw_info_size; ++i)
			{
				const BatchDrawInfo& info = batch_draw_info_data[i];
				const uint32 prog_index = info.ob->batch_draw_info[info.batch_i].getProgramIndex();
				if(prog_index != current_bound_prog_index)
				{
					ZoneScopedN("changing prog"); // Tracy profiler

					if(use_multi_draw_indirect)
						submitBufferedDrawCommands(); // Flush existing draw commands

					const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();

					prog->useProgram();
					current_bound_prog = prog;
					current_bound_prog_index = prog_index;
					current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.
					setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
					num_prog_changes++;
				}

				bindMeshData(*info.ob);

				drawBatchWithDenormalisedData(*info.ob, info.ob->batch_draw_info[info.batch_i], info.batch_i);
			}

			flushDrawCommandsAndUnbindPrograms();

			main_depth_copy_up_to_date = false; // Water wrote to the depth buffer.

#if !defined(EMSCRIPTEN)
			if(draw_wireframes)
				glPolygonMode(GL_FRONT_AND_BACK, GL_FILL); // Restore normal fill mode
#endif

			if(query_profiling_enabled && draw_water_gpu_timer->isRunning())
				draw_water_gpu_timer->endTimerQuery();
		}
	}

	endGPUSection(GPUSection_Water);
}


// Draw non-transparent (opaque) batches from objects
// Draw the scene into a probe capture cube face, from each object's probe_capture_batches.
//
// Separate from drawNonTransparentMaterialBatches() rather than sharing it, following how the shadow passes
// iterate depth_draw_batches in their own loop.  The material category filtering that function does was already
// applied when this list was built, so all that is left here is frustum culling, sorting and submission.
//
// Face culling stays off throughout: every key in this list has zero culling bits, so setFaceCulling() is never
// asked to enable it.  See rebuildObjectProbeCaptureBatches() for why that matters.
void OpenGLEngine::drawProbeCaptureBatches(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	DebugGroup debug_group("drawProbeCaptureBatches");

	temp_batch_draw_info.reserve(current_scene->objects.size());
	temp_batch_draw_info.resize(0);

	{
		const Planef* const frustum_clip_planes = current_scene->frustum_clip_planes;
		const int num_frustum_clip_planes       = current_scene->num_frustum_clip_planes;
		const js::AABBox frustum_aabb           = current_scene->frustum_aabb;

		const GLObjectRef* const current_scene_obs = current_scene->objects.vector.data();
		const size_t current_scene_obs_size        = current_scene->objects.vector.size();
		for(size_t i=0; i<current_scene_obs_size; ++i)
		{
			if(i + 16 < current_scene_obs_size)
			{
				_mm_prefetch((const char*)(&current_scene_obs[i + 16]->aabb_ws), _MM_HINT_T0);
				_mm_prefetch((const char*)(&current_scene_obs[i + 16]->aabb_ws) + 64, _MM_HINT_T0);
			}

			const GLObject* const ob = current_scene_obs[i].ptr();
			if(AABBIntersectsFrustum(frustum_clip_planes, num_frustum_clip_planes, frustum_aabb, ob->aabb_ws))
			{
				const size_t ob_batches_size                  = ob->probe_capture_batches.size();
				const GLObjectBatchDrawInfo* const ob_batches = ob->probe_capture_batches.data();
				for(uint32 z = 0; z < ob_batches_size; ++z)
				{
					const uint32 prog_index_and_face_culling = ob_batches[z].getProgramIndexAndFaceCulling();
					assert((prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK) == 0); // Culling must be off for captures.

					BatchDrawInfo info(
						prog_index_and_face_culling,
						ob->vao_and_vbo_key,
						ob, // object ptr
						z // batch_i
					);
					temp_batch_draw_info.push_back(info);
				}
			}
		}
	}

	sortBatchDrawInfos();

	// A program index no real program will have, so the first batch always takes the branch and binds.  The other
	// draw loops or this with SHIFTED_CULL_BACKFACE_BITS to match the culling state they establish; not needed
	// here, since nothing below reads the culling bits.
	uint32 current_prog_index_and_face_culling = 1000000;

	glDisable(GL_CULL_FACE); // Stays off for the whole pass - drawBackgroundEnvMap() may have enabled it.

	const BatchDrawInfo* const batch_draw_info_data = temp_batch_draw_info.data();
	const size_t batch_draw_info_size               = temp_batch_draw_info.size();
	for(size_t z=0; z<batch_draw_info_size; ++z)
	{
		const BatchDrawInfo& info = batch_draw_info_data[z];
		const GLObjectBatchDrawInfo& batch = info.ob->probe_capture_batches[info.batch_i];
		const uint32 prog_index_and_face_culling = batch.getProgramIndexAndFaceCulling();
		if(prog_index_and_face_culling != current_prog_index_and_face_culling)
		{
			if(use_multi_draw_indirect)
				submitBufferedDrawCommands(); // Flush existing draw commands

			// No face culling handling: every key here has zero culling bits, asserted above.
			const uint32 prog_index = prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK;
			if(prog_index != (current_prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK))
			{
				const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();
				prog->useProgram();
				current_bound_prog = prog;
				current_bound_prog_index = prog_index;
				current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.
				setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
			}

			current_prog_index_and_face_culling = prog_index_and_face_culling;
		}

		bindMeshData(*info.ob);

		drawBatchWithDenormalisedData(*info.ob, batch, info.batch_i);
	}

	flushDrawCommandsAndUnbindPrograms();
}


void OpenGLEngine::drawNonTransparentMaterialBatches(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	ZoneScopedN("Draw opaque obs"); // Tracy profiler
	DebugGroup debug_group("Draw opaque obs");
	TracyGpuZone("Draw opaque obs");

	if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && draw_opaque_obs_gpu_timer->isIdle())
		draw_opaque_obs_gpu_timer->beginTimerQuery();

	// Count the fragment shader invocations in this pass, for measuring overdraw.  Only one query is in flight at a time, and a new one is only issued
	// once the previous result has been read back, so this doesn't stall.
#if !defined(OSX) && !defined(EMSCRIPTEN)
	bool counting_frag_invocations = false;
	if(count_opaque_frag_invocations)
	{
		if(opaque_frag_invocations_query_pending)
		{
			GLuint available = 0;
			glGetQueryObjectuiv(opaque_frag_invocations_query, GL_QUERY_RESULT_AVAILABLE, &available);
			if(available)
			{
				glGetQueryObjectui64v(opaque_frag_invocations_query, GL_QUERY_RESULT, &last_num_opaque_frag_invocations);
				opaque_frag_invocations_query_pending = false;
			}
		}

		if(!opaque_frag_invocations_query_pending)
		{
			glBeginQuery(GL_FRAGMENT_SHADER_INVOCATIONS_ARB, opaque_frag_invocations_query);
			counting_frag_invocations = true;
		}
	}
#endif

	//conPrint("-----------------------------------------------drawNonTransparentMaterialBatches--------------------------------------");

	assertCurrentProgramIsZero();

	if(current_scene->render_to_main_render_framebuffer)
	{
		current_scene->main_render_framebuffer->bindForDrawing();
		assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name); // Check main colour renderbuffer is attached at GL_COLOR_ATTACHMENT0.
		assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT1) == current_scene->main_normal_renderbuffer->buffer_name); // Check main normal renderbuffer is attached at GL_COLOR_ATTACHMENT1.
		current_scene->main_render_framebuffer->setTwoDrawBuffers(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1); // Draw to colour and normal buffers.
	}
	else
	{
		if(this->target_frame_buffer)
		{
			this->target_frame_buffer->bindForDrawing();
			this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer, not normal buffer.
		}
		else
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer already set already for it.
	}
	

	//Timer timer;
	temp_batch_draw_info.reserve(current_scene->objects.size());
	temp_batch_draw_info.resize(0);

	uint64 num_frustum_culled = 0;
	{
		ZoneScopedN("frustum culling"); // Tracy profiler

		const Planef* frustum_clip_planes = current_scene->frustum_clip_planes;
		const int num_frustum_clip_planes = current_scene->num_frustum_clip_planes;
		const js::AABBox frustum_aabb = current_scene->frustum_aabb;
		const GLObjectRef* const current_scene_obs = current_scene->objects.vector.data();
		const size_t current_scene_obs_size        = current_scene->objects.vector.size();
		for(size_t i=0; i<current_scene_obs_size; ++i)
		{
			// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
			if(i + 16 < current_scene_obs_size)
			{	
				_mm_prefetch((const char*)(&current_scene_obs[i + 16]->aabb_ws), _MM_HINT_T0);
				_mm_prefetch((const char*)(&current_scene_obs[i + 16]->aabb_ws) + 64, _MM_HINT_T0);
			}

			const GLObject* const ob = current_scene_obs[i].ptr();
			if(AABBIntersectsFrustum(frustum_clip_planes, num_frustum_clip_planes, frustum_aabb, ob->aabb_ws))
			{
				const size_t ob_batch_draw_info_size                  = ob->batch_draw_info.size();
				const GLObjectBatchDrawInfo* const ob_batch_draw_info = ob->batch_draw_info.data();
				for(uint32 z = 0; z < ob_batch_draw_info_size; ++z)
				{
					const uint32 prog_index_and_flags = ob_batch_draw_info[z].program_index_and_flags;
					const uint32 prog_index_and_face_culling_flag = prog_index_and_flags & ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK;

#ifndef NDEBUG
					const bool face_culling = !ob->materials[ob->getUsedBatches()[z].material_index].simple_double_sided && !ob->materials[ob->getUsedBatches()[z].material_index].fancy_double_sided;
					const uint32 face_culling_bits = face_culling ? ((ob->ob_to_world_matrix_determinant >= 0.f) ? SHIFTED_CULL_BACKFACE_BITS : SHIFTED_CULL_FRONTFACE_BITS) : 0;
					assert(prog_index_and_face_culling_flag == (ob->materials[ob->getUsedBatches()[z].material_index].shader_prog->program_index | face_culling_bits));
					assert(BitUtils::isBitSet(prog_index_and_flags, MATERIAL_TRANSPARENT_BITFLAG) == ob->materials[ob->getUsedBatches()[z].material_index].transparent);

					// Check the denormalised vao_and_vbo_key is correct
					const uint32 vao_id = ob->mesh_data->vao_data_index;
					const uint32 vbo_id = (uint32)ob->mesh_data->vbo_handle.vbo_id;
					const uint32 indices_vbo_id = (uint32)ob->mesh_data->indices_vbo_handle.vbo_id;
					const uint32 index_type_bits = ob->mesh_data->index_type_bits;
					assert(ob->vao_and_vbo_key == makeVAOAndVBOKey(vao_id, vbo_id, indices_vbo_id, index_type_bits));
#endif
					// Draw primitives for the given material
					// If transparent bit is not set, and water bit is not set, and decal bit is not set, and the program has finished building:
					if((prog_index_and_flags & (PROGRAM_FINISHED_BUILDING_BITFLAG | MATERIAL_TRANSPARENT_BITFLAG | MATERIAL_WATER_BITFLAG | MATERIAL_DECAL_BITFLAG | MATERIAL_ALPHA_BLEND_BITFLAG | MATERIAL_ALPHA_PUNCH_THROUGH_BITFLAG)) == PROGRAM_FINISHED_BUILDING_BITFLAG)
					{
						BatchDrawInfo info(
							prog_index_and_face_culling_flag,
							ob->vao_and_vbo_key,
							ob, // object ptr
							(uint32)z // batch_i
						);

						// Set the high bit if this batch is doing alpha-testing, we want to draw these batches last.
						if(prog_index_and_flags & MATERIAL_ALPHA_TEST_BITFLAG)
							info.key |= (1u << BATCHDRAWINFO_ALPHA_TEST_BIT_INDEX);

						assert(((info.key << (32 - BATCHDRAWINFO_FACE_CULLING_BIT_INDEX)) >> (32 - BATCHDRAWINFO_FACE_CULLING_BIT_INDEX)) == ob->vao_and_vbo_key); // Zero out top 11 bits, should be equal to ob->vao_and_vbo_key.
						temp_batch_draw_info.push_back(info);
					}
				}
			}
			else
				num_frustum_culled++;
		} // End for each object in scene
	}
	//conPrint("Draw opaque make batch loop took " + timer.elapsedStringMSWIthNSigFigs(4) + " for " + toString(current_scene->objects.vector.size()) + " objects");

	Timer sort_timer;
	sortBatchDrawInfos();
	sort_timer.pause();

	// Draw sorted batches
	num_prog_changes = 0;
	num_vao_binds = 0;
	num_vbo_binds = 0;
	num_index_buf_binds = 0;
	uint32 num_face_culling_changes = 0;
	uint32 num_alpha_test_batches = 0;

	assertCurrentProgramIsZero();

	uint32 current_prog_index_and_face_culling = SHIFTED_CULL_BACKFACE_BITS | 1000000;
	glEnable(GL_CULL_FACE);
	glCullFace(GL_BACK);
	uint32 cur_alpha_testing = 0;

#if !defined(EMSCRIPTEN)
	if(draw_wireframes)
		glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
#endif

	// conPrint("================================================================================");
	// conPrint("OpenGLEngine::drawNonTransparentMaterialBatches()");

	//Timer timer3;
	const BatchDrawInfo* const batch_draw_info_data = temp_batch_draw_info.data();
	const size_t batch_draw_info_size = temp_batch_draw_info.size();
	for(size_t i=0; i<batch_draw_info_size; ++i)
	{
		const BatchDrawInfo& info = batch_draw_info_data[i];
		const GLObjectBatchDrawInfo& batch = info.ob->batch_draw_info[info.batch_i];
		const uint32 prog_index_and_face_culling = batch.getProgramIndexAndFaceCulling();

		[[maybe_unused]] const uint32 info_culling_bits = (info.key >> BATCHDRAWINFO_FACE_CULLING_BIT_INDEX) & 0x3; // Face culling bits from BatchDrawInfo info.
		[[maybe_unused]] const uint32 batch_culling_bits = (prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK) >> MATERIAL_FACE_CULLING_BIT_INDEX;
		assert(info_culling_bits == batch_culling_bits);

		if(prog_index_and_face_culling != current_prog_index_and_face_culling)
		{
			ZoneScopedN("changing prog or face culling"); // Tracy profiler

			if(use_multi_draw_indirect)
				submitBufferedDrawCommands(); // Flush existing draw commands

			const uint32 face_culling = prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK;
			if(face_culling != (current_prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK)) // If face culling changed:
			{
				//conPrint("Setting face culling to " + faceCullingBitsDescrip(face_culling));
				setFaceCulling(face_culling);
				num_face_culling_changes++;
			}

			const uint32 prog_index = prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK;
			if(prog_index != (current_prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK)) // If program index changed:
			{
				const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();

				// conPrint("---- Changed to program " + prog->prog_name + " (index " + toString(prog_index) + ") ----");

				prog->useProgram();
				current_bound_prog = prog;
				current_bound_prog_index = prog_index;
				current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.
				setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
				num_prog_changes++;
			}

			current_prog_index_and_face_culling = prog_index_and_face_culling;
		}

		// See if alpha testing became enabled, in which case enable alpha-to-coverage.
		// Note that beacuse BATCHDRAWINFO_ALPHA_TEST_BIT_INDEX = 31, which is the most significant bit, this transition only happens once, e.g. all objects with the alpha test bit set are drawn last.
		const uint32 alpha_testing = (info.key & (1u << BATCHDRAWINFO_ALPHA_TEST_BIT_INDEX));
		if(alpha_testing != cur_alpha_testing)
		{
			assert(alpha_testing);
			//conPrint("-----Changed to alpha_testing " + toString(alpha_testing) + " at i=" + toString(i) + "/" + toString(batch_draw_info_size) + "-----");
			cur_alpha_testing = alpha_testing;
			if(alpha_testing)
			{
				glEnable(GL_SAMPLE_ALPHA_TO_COVERAGE);
				num_alpha_test_batches = (uint32)(batch_draw_info_size - i); // All remaining batches should be alpha-tested.
			}
		}

		bindMeshData(*info.ob);

		drawBatchWithDenormalisedData(*info.ob, batch, info.batch_i);
	}

	if(current_scene->collect_stats)
	{
		last_num_alpha_test_batches = num_alpha_test_batches;
		last_num_obs_in_frustum = current_scene->objects.size() - num_frustum_culled;
		last_num_prog_changes = num_prog_changes;
		last_num_batches_bound = (uint32)batch_draw_info_size;
		last_num_vao_binds = num_vao_binds;
		last_num_vbo_binds = num_vbo_binds;
		last_num_index_buf_binds = num_index_buf_binds;
		last_num_indices_drawn = this->num_indices_submitted;
		last_num_face_culling_changes = num_face_culling_changes;
		last_draw_opaque_sort_time = sort_timer.elapsed();
	}
	this->num_indices_submitted = 0;

	flushDrawCommandsAndUnbindPrograms();

	// Restore state
	glDisable(GL_CULL_FACE); 
	glDisable(GL_SAMPLE_ALPHA_TO_COVERAGE);

#if !defined(EMSCRIPTEN)
	if(draw_wireframes)
		glPolygonMode(GL_FRONT_AND_BACK, GL_FILL); // Restore normal fill mode
#endif


	//------------------ Set alpha channel to 1.0 -------------------
	// On the web, alpha < 1 is used to punch holes through the webgl canvas to show elements below (web views).
	// However we don't want objects with alpha such as foliage (which writes alpha for alpha-to-coverage) to punch through the webgl canvas.
	// To get around that issue we will clear the alpha channel to 1.0 here.
	// Objects that actually do punch-through will be drawn later in drawAlphaPunchThroughObjects().
#if EMSCRIPTEN
	glColorMask(GL_FALSE, GL_FALSE, GL_FALSE, GL_TRUE); // Only write the alpha channel, leave the rendered image alone.

	// ClearBuffer is affected by the colour write mask, so this only touches alpha, and the RGB values passed here are discarded.
	if(current_scene->render_to_main_render_framebuffer)
		current_scene->main_render_framebuffer->clearFloatColourBuffer(/*draw buffer=*/0, Colour3f(0.f, 0.f, 0.f), /*alpha=*/1.f);
	else
		FrameBuffer::clearCurrentlyBoundFloatColourBuffer(/*drawbuffer=*/0, Colour3f(0.f, 0.f, 0.f), /*alpha=*/1.f);

	glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE); // Restore colourmask
#endif
	//---------------------------------------------------------------


	if(query_profiling_enabled && draw_opaque_obs_gpu_timer->isRunning())
		draw_opaque_obs_gpu_timer->endTimerQuery();

#if !defined(OSX) && !defined(EMSCRIPTEN)
	if(counting_frag_invocations)
	{
		glEndQuery(GL_FRAGMENT_SHADER_INVOCATIONS_ARB);
		opaque_frag_invocations_query_pending = true;
	}
#endif

	//conPrint("Draw opaque batches took " + timer3.elapsedStringMSWIthNSigFigs(4) + " for " + toString(num_batches_bound) + " batches");

	endGPUSection(GPUSection_OpaqueObs);
}


void OpenGLEngine::drawTransparentMaterialBatches(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	ZoneScopedN("Draw transparent obs"); // Tracy profiler
	DebugGroup debug_group("Draw transparent obs");
	TracyGpuZone("Draw transparent obs");
	assertCurrentProgramIsZero();

	if(current_scene->render_to_main_render_framebuffer)
	{
		current_scene->main_render_framebuffer->bindForDrawing();
		assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name); // Check main colour renderbuffer is attached at GL_COLOR_ATTACHMENT0.
		if(use_order_indep_transparency)
		{
			current_scene->main_render_framebuffer->attachRenderBuffersAndBindForDrawing(
				*current_scene->total_transmittance_renderbuffer, GL_COLOR_ATTACHMENT0, // Replaces color buffer as GL_COLOR_ATTACHMENT0
				*current_scene->transparent_accum_renderbuffer,   GL_COLOR_ATTACHMENT1  // Replaces normal buffer as GL_COLOR_ATTACHMENT1
			);
			current_scene->main_render_framebuffer->setTwoDrawBuffers(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1); // Draw to two colour buffers:  total_transmittance, transparent_accum.

			// Clear total_transmittance_texture (GL_COLOR_ATTACHMENT0).
			current_scene->main_render_framebuffer->clearFloatColourBuffer(/*drawbuffer=*/0, Colour3f(1.f), /*alpha=*/1.f);

			// Clear transparent_accum_texture buffer (GL_COLOR_ATTACHMENT1)
			current_scene->main_render_framebuffer->clearFloatColourBuffer(/*drawbuffer=*/1, Colour3f(0.f), /*alpha=*/0.f);
		}
		else
		{
			current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer
		}
	}
	else
	{
		if(this->target_frame_buffer)
		{
			this->target_frame_buffer->bindForDrawing();
			this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer, not normal buffer.
		}
		else
			glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer already set already for it.
	}


	glEnable(GL_BLEND);

	if(use_order_indep_transparency && current_scene->render_to_main_render_framebuffer)
	{
		// glBlendFunci is only in OpenGL ES 3.2+ so we can't use it in Emscripten.
#if defined(EMSCRIPTEN)
		assert(0); // Shouldn't be using order_indep_transparency in Emscripten.
#else
		// For colour buffer 0 (total_transmittance_texture), transparent shader outputs transmittance as output 0.  We multiply the existing buffer colour with that transmittance.
		// res = source * 0 + dest * source = source * dest
		// res = transmittance * dest
		glBlendFunci(/*buf=*/0, /*source factor=*/GL_ZERO, /*destination factor=*/GL_SRC_COLOR);
	
		// For colour buffer 1 (transparent_accum_texture), accumulate the scattered and emitted light by the material (accum_out).
		// res = source * 1 + dest * 1 = source + dest
		// res = accum_out + dest
		glBlendFunci(/*buf=*/1, /*source factor=*/GL_ONE, /*destination factor=*/GL_ONE);
#endif
	}
	else
	{
		// We will use source factor = 1  (source factor is the blending factor for incoming colour).
		// To apply an alpha factor to the source colour if desired, we can just multiply by alpha in the fragment shader.
		// For completely additive blending (hologram shader), we don't multiply by alpha in the fragment shader, and set a fragment colour with alpha = 0, so dest factor = 1 - 0 = 1.
		// See https://gamedev.stackexchange.com/a/143117

		glBlendFunc(/*source factor=*/GL_ONE, /*destination factor=*/GL_ONE_MINUS_SRC_ALPHA);
	}


	glDepthMask(GL_FALSE); // Disable writing to depth buffer - we don't want to occlude other transparent objects.

	temp_batch_draw_info.resize(0);

	const GLObjectRef* const current_scene_trans_obs = current_scene->transparent_objects.vector.data();
	const size_t current_scene_trans_obs_size        = current_scene->transparent_objects.vector.size();
	for(size_t q=0; q<current_scene_trans_obs_size; ++q)
	{
		// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
		if(q + 16 < current_scene_trans_obs_size)
		{	
			_mm_prefetch((const char*)(&current_scene_trans_obs[q + 16]->aabb_ws), _MM_HINT_T0);
			_mm_prefetch((const char*)(&current_scene_trans_obs[q + 16]->aabb_ws) + 64, _MM_HINT_T0);
		}

		const GLObject* const ob = current_scene_trans_obs[q].ptr();
		if(AABBIntersectsFrustum(current_scene->frustum_clip_planes, current_scene->num_frustum_clip_planes, current_scene->frustum_aabb, ob->aabb_ws))
		{
			const size_t ob_batch_draw_info_size                  = ob->batch_draw_info.size();
			const GLObjectBatchDrawInfo* const ob_batch_draw_info = ob->batch_draw_info.data();
			for(uint32 z = 0; z < ob_batch_draw_info_size; ++z)
			{
				const uint32 prog_index_and_flags = ob_batch_draw_info[z].program_index_and_flags;
				const uint32 prog_index_and_face_culling_flag = prog_index_and_flags & ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK;

#ifndef NDEBUG
				const bool face_culling = !ob->materials[ob->getUsedBatches()[z].material_index].simple_double_sided && !ob->materials[ob->getUsedBatches()[z].material_index].fancy_double_sided;
				const uint32 face_culling_bits = face_culling ? ((ob->ob_to_world_matrix_determinant >= 0.f) ? SHIFTED_CULL_BACKFACE_BITS : SHIFTED_CULL_FRONTFACE_BITS) : 0;
				assert(prog_index_and_face_culling_flag == (ob->materials[ob->getUsedBatches()[z].material_index].shader_prog->program_index | face_culling_bits));
				assert(BitUtils::isBitSet(prog_index_and_flags, MATERIAL_TRANSPARENT_BITFLAG) == ob->materials[ob->getUsedBatches()[z].material_index].transparent);
#endif
				if(BitUtils::areBitsSet(prog_index_and_flags, PROGRAM_FINISHED_BUILDING_BITFLAG | MATERIAL_TRANSPARENT_BITFLAG)) // If transparent bit is set, and program has finished building:
				{
					BatchDrawInfo info(
						prog_index_and_face_culling_flag,
						ob->vao_and_vbo_key,
						ob, // object ptr
						(uint32)z // batch_i
					);
					temp_batch_draw_info.push_back(info);
				}
			}
		}
	}

	sortBatchDrawInfos();

	// Draw sorted batches
	const BatchDrawInfo* const batch_draw_info_data = temp_batch_draw_info.data();
	const size_t batch_draw_info_size = temp_batch_draw_info.size();
	for(size_t i=0; i<batch_draw_info_size; ++i)
	{
		const BatchDrawInfo& info = batch_draw_info_data[i];
		const uint32 prog_index = info.ob->batch_draw_info[info.batch_i].getProgramIndex();
		const bool program_changed = checkUseProgram(prog_index);
		if(program_changed)
		{
			const OpenGLProgram* prog = prog_vector[prog_index].ptr();
			//conPrint("---- Changed to program " + prog->prog_name + " (index " + toString(prog_index) + ") ----");
			setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
		}

		bindMeshData(*info.ob);
		drawBatchWithDenormalisedData(*info.ob, info.ob->batch_draw_info[info.batch_i], info.batch_i);
	}

	flushDrawCommandsAndUnbindPrograms();

	glDepthMask(GL_TRUE); // Re-enable writing to depth buffer.
	glDisable(GL_BLEND);

#if !defined(EMSCRIPTEN)
	glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
#endif
	


	if(use_order_indep_transparency && current_scene->render_to_main_render_framebuffer)
	{
		//----------------------- Copy total_transmittance render buffer to total_transmittance_copy_texture -----------------------
		current_scene->main_render_copy_framebuffer->attachTextures(*current_scene->total_transmittance_copy_texture, GL_COLOR_ATTACHMENT0,
		                                                            *current_scene->transparent_accum_copy_texture,   GL_COLOR_ATTACHMENT1);

		blitFrameBuffer(/*src_framebuffer=*/*current_scene->main_render_framebuffer, /*dest_framebuffer=*/*current_scene->main_render_copy_framebuffer, 
				/*num_buffers_to_copy=*/2, // Copy total_transmittance and transparent_accum buffer
				/*copy_buf0_colour=*/true, /*copy_buf0_depth=*/false);

		// main_render_framebuffer->discardContents(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1); // Discard total_transmittance and transparent_accum now it has been copied out of

		// Restore render buffer bindings for main_render_framebuffer and main_render_copy_framebuffer
		current_scene->main_render_framebuffer->attachRenderBuffers(*current_scene->main_colour_renderbuffer, GL_COLOR_ATTACHMENT0,
		                                                            *current_scene->main_normal_renderbuffer, GL_COLOR_ATTACHMENT1);
		current_scene->main_render_copy_framebuffer->attachTextures(*current_scene->main_colour_copy_texture, GL_COLOR_ATTACHMENT0,
		                                                            *current_scene->main_normal_copy_texture, GL_COLOR_ATTACHMENT1);
	}

	endGPUSection(GPUSection_TransparentObs);
}


// Draws to prepass_framebuffer
void OpenGLEngine::drawColourAndDepthPrePass(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	if(current_scene->render_to_main_render_framebuffer)
	{
		ZoneScopedN("colour and depth pre-pass"); // Tracy profiler
		DebugGroup debug_group("colour and depth pre-pass");
		TracyGpuZone("colour and depth pre-pass");

		if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && col_and_depth_pre_pass_gpu_timer->isIdle())
			col_and_depth_pre_pass_gpu_timer->beginTimerQuery();

		assertCurrentProgramIsZero();

		// We will be drawing into these textures (prepass_colour_texture, prepass_normal_texture, prepass_depth_texture), so unbind them from texture units.
		unbindTextureFromTextureUnit(GL_TEXTURE_2D, PREPASS_COLOUR_TEXTURE_UNIT_INDEX);
		unbindTextureFromTextureUnit(GL_TEXTURE_2D, PREPASS_NORMAL_TEXTURE_UNIT_INDEX);
		unbindTextureFromTextureUnit(GL_TEXTURE_2D, PREPASS_DEPTH_TEXTURE_UNIT_INDEX);


		// Draw into the multisampled pre-pass framebuffer, which is resolved to prepass_framebuffer below.
		current_scene->prepass_msaa_framebuffer->bindForDrawing();

#if !defined(EMSCRIPTEN) // WebGL doesn't have multisample toggling.
		glEnable(GL_MULTISAMPLE); // Multisampling may be disabled for the main pass (settings.msaa_samples <= 1), but we want it for the pre-pass.
#endif

		glViewport(0, 0, (GLsizei)current_scene->prepass_framebuffer->xRes(), (GLsizei)current_scene->prepass_framebuffer->yRes());

		// Clear colour buffer
		current_scene->prepass_msaa_framebuffer->clearFloatColourBuffer(/*draw_buffer=*/0, current_scene->background_colour, /*alpha=*/1.f);

		// Clear normal buffer.  Note that we have to use the uint version for clearing the normal buffer if it's an uint format.
		if(normal_texture_is_uint)
			current_scene->prepass_msaa_framebuffer->clearUIntColourBuffer(/*draw_buffer=*/1, /*r=*/0, 0, 0, 0);
		else
			current_scene->prepass_msaa_framebuffer->clearFloatColourBuffer(/*draw_buffer=*/1, Colour3f(0.f), /*alpha=*/0.f);

		// Clear depth buffer
		FrameBuffer::clearCurrentlyBoundDepthBuffer(use_reverse_z ? 0.000001f : 0.999999f); // For reversed-z, the 'far' z value is 0, instead of 1.



		const Vec4f campos_ws = this->getCameraPositionWS();

		//Timer timer;
		temp_batch_draw_info.reserve(current_scene->objects.size());
		temp_batch_draw_info.resize(0);

		uint64 num_frustum_culled = 0;
		{
			ZoneScopedN("frustum culling"); // Tracy profiler

			const Planef* frustum_clip_planes = current_scene->frustum_clip_planes;
			const int num_frustum_clip_planes = current_scene->num_frustum_clip_planes;
			const js::AABBox frustum_aabb = current_scene->frustum_aabb;
			const GLObjectRef* const current_scene_obs = current_scene->objects.vector.data();
			const size_t current_scene_obs_size        = current_scene->objects.vector.size();
			for(size_t i=0; i<current_scene_obs_size; ++i)
			{
				// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
				if(i + 16 < current_scene_obs_size)
				{	
					_mm_prefetch((const char*)(&current_scene_obs[i + 16]->aabb_ws), _MM_HINT_T0);
					_mm_prefetch((const char*)(&current_scene_obs[i + 16]->aabb_ws) + 64, _MM_HINT_T0);
				}

				const GLObject* const ob = current_scene_obs[i].ptr();
				if(AABBIntersectsFrustum(frustum_clip_planes, num_frustum_clip_planes, frustum_aabb, ob->aabb_ws))
				{
					// Only draw objects near to camera
					if(ob->aabb_ws.distanceToPoint(campos_ws) > 80.f)
						continue;

					const size_t ob_batch_draw_info_size                  = ob->batch_draw_info.size();
					const GLObjectBatchDrawInfo* const ob_batch_draw_info = ob->batch_draw_info.data();
					for(uint32 z = 0; z < ob_batch_draw_info_size; ++z)
					{
						const uint32 prog_index_and_flags = ob_batch_draw_info[z].program_index_and_flags;
						const uint32 prog_index_and_face_culling_flag = prog_index_and_flags & ISOLATE_PROG_INDEX_AND_FACE_CULLING_MASK;

	#ifndef NDEBUG
						//const bool face_culling = !ob->materials[ob->depth_draw_batches[z].material_data_or_mat_index].simple_double_sided && !ob->materials[ob->depth_draw_batches[z].material_data_or_mat_index].fancy_double_sided;
						//assert(prog_index_and_face_culling_flag == (ob->materials[ob->getUsedBatches()[z].material_index].shader_prog->program_index | (face_culling ? BACKFACE_CULLING_BITFLAG : 0)));
						//assert(BitUtils::isBitSet(prog_index_and_flags, MATERIAL_TRANSPARENT_BITFLAG) == ob->materials[ob->getUsedBatches()[z].material_index].transparent);

						// Check the denormalised vao_and_vbo_key is correct
						const uint32 vao_id = ob->mesh_data->vao_data_index;
						const uint32 vbo_id = (uint32)ob->mesh_data->vbo_handle.vbo_id;
						const uint32 indices_vbo_id = (uint32)ob->mesh_data->indices_vbo_handle.vbo_id;
						const uint32 index_type_bits = ob->mesh_data->index_type_bits;
						assert(ob->vao_and_vbo_key == makeVAOAndVBOKey(vao_id, vbo_id, indices_vbo_id, index_type_bits));
	#endif
						// Draw primitives for the given material
						// If transparent bit is not set, and water bit is not set, and decal bit is not set, and the program has finished building:
						if((prog_index_and_flags & (PROGRAM_FINISHED_BUILDING_BITFLAG | MATERIAL_TRANSPARENT_BITFLAG | MATERIAL_WATER_BITFLAG | MATERIAL_DECAL_BITFLAG | MATERIAL_ALPHA_BLEND_BITFLAG)) == PROGRAM_FINISHED_BUILDING_BITFLAG)
						{
							BatchDrawInfo info(
								prog_index_and_face_culling_flag,
								ob->vao_and_vbo_key,
								ob, // object ptr
								(uint32)z // batch_i
							);
							temp_batch_draw_info.push_back(info);
						}
					}
				}
				else
					num_frustum_culled++;
			} // End for each object in scene

			if(current_scene->collect_stats)
				this->last_num_obs_in_frustum = current_scene->objects.size() - num_frustum_culled;
		}
		//conPrint("Draw opaque make batch loop took " + timer.elapsedStringNSigFigs(4));

		sortBatchDrawInfos();

		// Draw sorted batches
		num_prog_changes = 0;
		uint32 num_batches_bound = 0;
		num_vao_binds = 0;
		num_vbo_binds = 0;
		num_index_buf_binds = 0;
		uint32 num_face_culling_changes = 0;

		assertCurrentProgramIsZero();

		uint32 current_prog_index_and_face_culling = SHIFTED_CULL_BACKFACE_BITS | 1000000;
		glEnable(GL_CULL_FACE);
		glCullFace(GL_BACK);

	#if !defined(EMSCRIPTEN)
		if(draw_wireframes)
			glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
	#endif

		//Timer timer3;
		const BatchDrawInfo* const batch_draw_info_data = temp_batch_draw_info.data();
		const size_t batch_draw_info_size = temp_batch_draw_info.size();
		for(size_t i=0; i<batch_draw_info_size; ++i)
		{
			const BatchDrawInfo& info = batch_draw_info_data[i];
			const GLObjectBatchDrawInfo& batch = info.ob->batch_draw_info[info.batch_i];
			const uint32 prog_index_and_face_culling = batch.getProgramIndexAndFaceCulling();
			if(prog_index_and_face_culling != current_prog_index_and_face_culling)
			{
				ZoneScopedN("changing prog"); // Tracy profiler

				if(use_multi_draw_indirect)
					submitBufferedDrawCommands(); // Flush existing draw commands

				const uint32 face_culling      = prog_index_and_face_culling         & ISOLATE_FACE_CULLING_MASK;
				const uint32 prev_face_culling = current_prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK;
				if(face_culling != prev_face_culling)
				{
					setFaceCulling(face_culling);
					num_face_culling_changes++;
				}

				const uint32 prog_index = prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK;
				if(prog_index != (current_prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK)) // If prog index changed:
				{
					const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();
					//conPrint("---- Changed to program " + prog->prog_name + " (index " + toString(prog_index) + ") ----");
					prog->useProgram();
					current_bound_prog = prog;
					current_bound_prog_index = prog_index;
					current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.
					setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
					num_prog_changes++;
				}

				current_prog_index_and_face_culling = prog_index_and_face_culling;
			}

			bindMeshData(*info.ob);
			num_batches_bound++;

			drawBatchWithDenormalisedData(*info.ob, batch, info.batch_i);
		}

		/*if(current_scene->collect_stats)
		{
			last_num_prog_changes = num_prog_changes;
			last_num_batches_bound = num_batches_bound;
			last_num_vao_binds = num_vao_binds;
			last_num_vbo_binds = num_vbo_binds;
			last_num_index_buf_binds = num_index_buf_binds;
			last_num_indices_drawn = this->num_indices_submitted;
			last_num_face_culling_changes = num_face_culling_changes;
		}
		this->num_indices_submitted = 0;*/

		flushDrawCommandsAndUnbindPrograms();

		glDisable(GL_CULL_FACE); // Restore

	#if !defined(EMSCRIPTEN)
		if(draw_wireframes)
			glPolygonMode(GL_FRONT_AND_BACK, GL_FILL); // Restore normal fill mode

		if(settings.msaa_samples <= 1)
			glDisable(GL_MULTISAMPLE); // Restore, see setMSAASamples().
	#endif

		// Resolve the multisampled pre-pass to prepass_framebuffer, taking the closest sample in each pixel.  See prepass_resolve_frag_shader.glsl.
		{
			current_scene->prepass_framebuffer->bindForDrawing();

			prepass_resolve_prog->useProgram();
			bindTextureUnitToSampler(*current_scene->prepass_msaa_colour_texture, PREPASS_COLOUR_TEXTURE_UNIT_INDEX, prepass_resolve_colour_tex_location);
			bindTextureUnitToSampler(*current_scene->prepass_msaa_normal_texture, PREPASS_NORMAL_TEXTURE_UNIT_INDEX, prepass_resolve_normal_tex_location);
			bindTextureUnitToSampler(*current_scene->prepass_msaa_depth_texture,  PREPASS_DEPTH_TEXTURE_UNIT_INDEX,  prepass_resolve_depth_tex_location);
			glUniform1i(prepass_resolve_num_samples_location, current_scene->prepass_msaa_depth_texture->MSAASamples());

			glDepthFunc(GL_ALWAYS); // Write the resolved depth (gl_FragDepth) regardless of what is in the depth buffer.

			bindMeshData(*unit_quad_meshdata);
			drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(),
				unit_quad_meshdata->vbo_handle.base_vertex);

			glDepthFunc(use_reverse_z ? GL_GREATER : GL_LESS); // Restore

			unbindTextureFromTextureUnit(*current_scene->prepass_msaa_colour_texture, PREPASS_COLOUR_TEXTURE_UNIT_INDEX);
			unbindTextureFromTextureUnit(*current_scene->prepass_msaa_normal_texture, PREPASS_NORMAL_TEXTURE_UNIT_INDEX);
			unbindTextureFromTextureUnit(*current_scene->prepass_msaa_depth_texture,  PREPASS_DEPTH_TEXTURE_UNIT_INDEX);

			flushDrawCommandsAndUnbindPrograms();
		}

		if(query_profiling_enabled && col_and_depth_pre_pass_gpu_timer->isRunning())
			col_and_depth_pre_pass_gpu_timer->endTimerQuery();

		// Restore viewport
		glViewport(0, 0, current_scene->viewport_w, current_scene->viewport_h);
	}
}


// Blits from prepass_framebuffer to prepass_copy_framebuffer
// Computes SSAO, writes output to compute_ssao_framebuffer / compute_ssao_texture
void OpenGLEngine::computeSSAO(const Matrix4f& /*proj_matrix*/)
{
	if(current_scene->render_to_main_render_framebuffer)
	{
		assertCurrentProgramIsZero();

		{
			ZoneScopedN("computeSSAO"); // Tracy profiler
			TracyGpuZone("computeSSAO");
			DebugGroup debug_group("computeSSAO");
		
			
			if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && compute_ssao_gpu_timer->isIdle())
				compute_ssao_gpu_timer->beginTimerQuery();

			glViewport(0, 0, (GLsizei)current_scene->prepass_framebuffer->xRes(), (GLsizei)current_scene->prepass_framebuffer->yRes());

			// Unbind ssao_depth_normal_texture before binding compute_ssao_framebuffer (which writes to it) to avoid a texture feedback loop.
			unbindTextureFromTextureUnit(GL_TEXTURE_2D, PREPASS_DEPTH_TEXTURE_UNIT_INDEX);

			current_scene->compute_ssao_framebuffer->bindForDrawing();
			current_scene->compute_ssao_framebuffer->setThreeDrawBuffers(GL_COLOR_ATTACHMENT0, GL_COLOR_ATTACHMENT1, GL_COLOR_ATTACHMENT2);


			glDepthMask(GL_FALSE); // Don't write to z-buffer
			glDisable(GL_DEPTH_TEST); // Disable depth testing

			// Position quad to cover viewport
			const float use_z = 0.5f; // Use a z value that will be in the clip volume for both default and reverse z.
			const Matrix4f ob_to_world_matrix = Matrix4f::scaleMatrix(2.f, 2.f, 1.f) * Matrix4f::translationMatrix(Vec4f(-0.5, -0.5, use_z, 0));

			const OpenGLMeshRenderData& mesh_data = *outline_quad_meshdata;
			bindMeshData(mesh_data);
			for(uint32 z = 0; z < mesh_data.batches.size(); ++z)
			{
				checkUseProgram(compute_ssao_prog.ptr());

				glUniformMatrix4fv(compute_ssao_prog->model_matrix_loc, 1, false, /*ob->*/ob_to_world_matrix.e);

				bindTextureUnitToSampler(*current_scene->prepass_colour_texture, PREPASS_COLOUR_TEXTURE_UNIT_INDEX, compute_ssao_prog->uniform_locations.diffuse_tex_location);
				bindTextureUnitToSampler(*current_scene->prepass_normal_texture, PREPASS_NORMAL_TEXTURE_UNIT_INDEX, compute_ssao_normal_tex_location);
				bindTextureUnitToSampler(*current_scene->prepass_depth_texture,  PREPASS_DEPTH_TEXTURE_UNIT_INDEX,  compute_ssao_depth_tex_location);

				// This is a uniform rather than a constant in the shader, so that the shader compiler doesn't fully unroll the stepping loop: on AMD (RX 9060 XT) the
				// unrolled loop is about 10% slower.
				glUniform1i(compute_ssao_num_steps_location, /*num_steps=*/22);

				drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)mesh_data.batches[0].num_indices, mesh_data.getIndexType(), (void*)mesh_data.getBatch0IndicesTotalBufferOffset(), mesh_data.vbo_handle.base_vertex);
			}

			flushDrawCommandsAndUnbindPrograms();


			if(query_profiling_enabled && compute_ssao_gpu_timer->isRunning())
				compute_ssao_gpu_timer->endTimerQuery();
		}


		//-------------------------------- Execute blur SSAO shader --------------------------------
		{
			ZoneScopedN("blurSSAO"); // Tracy profiler
			TracyGpuZone("blurSSAO");
			DebugGroup debug_group("blurSSAO");
			
			if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && blur_ssao_gpu_timer->isIdle())
				blur_ssao_gpu_timer->beginTimerQuery();

			blur_ssao_prog->useProgram();
			glViewport(0, 0, (int)current_scene->blurred_ssao_framebuffer_x->xRes(), (int)current_scene->blurred_ssao_framebuffer_x->yRes()); // Set viewport to target texture size
			assert(current_scene->blurred_ssao_framebuffer->xRes() == current_scene->blurred_ssao_framebuffer_x->xRes() && current_scene->blurred_ssao_framebuffer->xRes() == current_scene->blurred_ssao_specular_framebuffer->xRes());

			// Blur irradiance + AO texture

			// First blur in x direction
			// Input: ssao_texture, prepass_colour_copy_texture (for roughness) prepass_depth_copy_texture, prepass_normal_copy_texture
			// Output: blurred_ssao_texture_x (via blurred_ssao_framebuffer_x)
			{
				current_scene->blurred_ssao_framebuffer_x->bindForDrawing();

				bindTextureUnitToSampler(*current_scene->ssao_texture, /*texture_unit_index=*/SSAO_TEXTURE_UNIT_INDEX, /*sampler_uniform_location=*/blur_ssao_prog->albedo_texture_loc);
				bindTextureUnitToSampler(*current_scene->ssao_depth_normal_texture, /*texture_unit_index=*/PREPASS_NORMAL_TEXTURE_UNIT_INDEX, /*sampler_uniform_location=*/blur_ssao_depth_normal_tex_location); // Uses the prepass normal texture unit, as the blur doesn't need the prepass normal texture.  The prepass normal texture is rebound afterwards.
				bindTextureUnitToSampler(*current_scene->prepass_colour_texture, /*texture_unit_index=*/PREPASS_COLOUR_TEXTURE_UNIT_INDEX, /*sampler_uniform_location=*/blur_ssao_prog->uniform_locations.main_colour_texture_location);

				glUniform1i(blur_ssao_prog->user_uniform_info[0].loc, /*val=*/1); // set blur_x = 1

				// Draw quad
				drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), 
					unit_quad_meshdata->vbo_handle.base_vertex); 
			}

			// Do blur in y direction
			// Input: blurred_ssao_texture_x, prepass textures
			// Output: blurred_ssao_texture (via blurred_ssao_framebuffer)
			{
				current_scene->blurred_ssao_framebuffer->bindForDrawing();

				bindTextureUnitToSampler(*current_scene->blurred_ssao_texture_x, /*texture_unit_index=*/SSAO_TEXTURE_UNIT_INDEX, /*sampler_uniform_location=*/blur_ssao_prog->albedo_texture_loc);

				bindTextureUnitToSampler(*current_scene->ssao_depth_normal_texture, /*texture_unit_index=*/PREPASS_NORMAL_TEXTURE_UNIT_INDEX, /*sampler_uniform_location=*/blur_ssao_depth_normal_tex_location); // Uses the prepass normal texture unit, as the blur doesn't need the prepass normal texture.  The prepass normal texture is rebound afterwards.
				bindTextureUnitToSampler(*current_scene->prepass_colour_texture, /*texture_unit_index=*/PREPASS_COLOUR_TEXTURE_UNIT_INDEX, /*sampler_uniform_location=*/blur_ssao_prog->uniform_locations.main_colour_texture_location);

				glUniform1i(blur_ssao_prog->user_uniform_info[0].loc, /*val=*/0); // set blur_x = 0

				// Draw quad
				drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), 
					unit_quad_meshdata->vbo_handle.base_vertex); 
			}


			// Blur specular texture.  Borrows texture units whose usual textures aren't needed until after these passes: they are rebound or unbound below.
			{
				const int units[6] = { SSAO_TEXTURE_UNIT_INDEX, SSAO_SPECULAR_TEXTURE_UNIT_INDEX, PREPASS_COLOUR_TEXTURE_UNIT_INDEX, PREPASS_DEPTH_TEXTURE_UNIT_INDEX,
					CLOUD_TEXTURE_UNIT_INDEX, // Only used by the cloud composite pass, which binds it itself.
					PREPASS_NORMAL_TEXTURE_UNIT_INDEX };
				ssr_blur_pyramid->blur(*current_scene->ssr_blur_pyramid_textures.ptr(), *current_scene->ssao_specular_texture, *current_scene->ssao_depth_normal_texture,
					*current_scene->blurred_ssao_specular_framebuffer, *unit_quad_meshdata, units);
				unbindTextureFromTextureUnit(GL_TEXTURE_2D, CLOUD_TEXTURE_UNIT_INDEX);
			}

			if(query_profiling_enabled && blur_ssao_gpu_timer->isRunning())
				blur_ssao_gpu_timer->endTimerQuery();


			// unbind textures that aren't used by standard materials.
			unbindTextureFromTextureUnit(*current_scene->prepass_colour_texture, PREPASS_COLOUR_TEXTURE_UNIT_INDEX);

			// restore bindings
			bindTextureToTextureUnit(*current_scene->blurred_ssao_texture, /*texture_unit_index=*/SSAO_TEXTURE_UNIT_INDEX);
			bindTextureToTextureUnit(*current_scene->blurred_ssao_specular_texture, /*texture_unit_index=*/SSAO_SPECULAR_TEXTURE_UNIT_INDEX);

			bindTextureToTextureUnit(*current_scene->prepass_normal_texture, /*texture_unit_index=*/PREPASS_NORMAL_TEXTURE_UNIT_INDEX);
			// Bind the packed depth+normal texture to PREPASS_DEPTH_TEXTURE_UNIT_INDEX so phong_frag_shader can read both linear depth and camera-space normal in a single fetch.
			bindTextureToTextureUnit(current_scene->ssao_depth_normal_texture ? *current_scene->ssao_depth_normal_texture : *current_scene->prepass_depth_texture, /*texture_unit_index=*/PREPASS_DEPTH_TEXTURE_UNIT_INDEX);


			flushDrawCommandsAndUnbindPrograms();
		}

		glEnable(GL_DEPTH_TEST); // Restore depth testing
		glDepthMask(GL_TRUE); // Restore
		glViewport(0, 0, current_scene->viewport_w, current_scene->viewport_h); // Restore viewport
	}
}


void OpenGLEngine::drawAlwaysVisibleObjects(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	// These are objects like the move/rotate gizmo arrows, that should be visible even when behind other objects.
	// The drawing strategy for these will be:
	// Draw once without depth testing, and without depth writes, but with blending, so they are always partially visible.
	// Then draw again with depth testing, so they look proper when not occluded by another object.

	assertCurrentProgramIsZero();
	DebugGroup debug_group("drawAlwaysVisibleObjects()");
	TracyGpuZone("drawAlwaysVisibleObjects");

	if(!current_scene->always_visible_objects.empty())
	{
		main_depth_copy_up_to_date = false; // The second pass below writes to the depth buffer.
		ZoneScopedN("Draw always visible"); // Tracy profiler

		if(current_scene->render_to_main_render_framebuffer)
		{
			current_scene->main_render_framebuffer->bindForDrawing();
			assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name); // Check main colour renderbuffer is attached at GL_COLOR_ATTACHMENT0.			
			current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just write to colour buffer
		}
		else
		{
			if(this->target_frame_buffer)
			{
				this->target_frame_buffer->bindForDrawing();
				this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer, not normal buffer.
			}
			else
				glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer already set already for it.
		}


		glDisable(GL_DEPTH_TEST); // Turn off depth testing
		glDepthMask(GL_FALSE); // Disable writing to depth buffer.

		glEnable(GL_BLEND);
		glBlendFunc(GL_CONSTANT_ALPHA, GL_ONE_MINUS_CONSTANT_ALPHA);
		glBlendColor(1, 1, 1, 0.75f);
		

		glEnable(GL_CULL_FACE); // We will cull backfaces, since we are not doing depth testing, to make it looks slightly less weird.
		glCullFace(GL_BACK);

		for(auto it = current_scene->always_visible_objects.begin(); it != current_scene->always_visible_objects.end(); ++it)
		{
			const GLObject* const ob = it->getPointer();
			if(AABBIntersectsFrustum(current_scene->frustum_clip_planes, current_scene->num_frustum_clip_planes, current_scene->frustum_aabb, ob->aabb_ws))
			{
				const OpenGLMeshRenderData& mesh_data = *ob->mesh_data;
				bindMeshData(*ob); // Bind the mesh data, which is the same for all batches.
				for(uint32 z = 0; z < mesh_data.batches.size(); ++z)
				{
					const uint32 mat_index = mesh_data.batches[z].material_index;
					const bool program_changed = checkUseProgram(ob->materials[mat_index].shader_prog.ptr()); // TODO: use sorting for these draws
					if(program_changed)
						setSharedUniformsForProg(*ob->materials[mat_index].shader_prog, view_matrix, proj_matrix);
					drawBatch(*ob, ob->materials[mat_index], *ob->materials[mat_index].shader_prog, mesh_data, mesh_data.batches[z], /*batch_index=*/z); // Draw primitives for the given material
				}
			}
		}

		flushDrawCommandsAndUnbindPrograms();

		glDisable(GL_CULL_FACE);

		glDepthMask(GL_TRUE); // Re-enable writing to depth buffer.
		glDisable(GL_BLEND);

		glEnable(GL_DEPTH_TEST); // Restore depth testing

		// Re-draw objects over the top where not occluded.
		for(auto it = current_scene->always_visible_objects.begin(); it != current_scene->always_visible_objects.end(); ++it)
		{
			const GLObject* const ob = it->getPointer();
			if(AABBIntersectsFrustum(current_scene->frustum_clip_planes, current_scene->num_frustum_clip_planes, current_scene->frustum_aabb, ob->aabb_ws))
			{
				const OpenGLMeshRenderData& mesh_data = *ob->mesh_data;
				bindMeshData(*ob); // Bind the mesh data, which is the same for all batches.
				for(uint32 z = 0; z < mesh_data.batches.size(); ++z)
				{
					const uint32 mat_index = mesh_data.batches[z].material_index;
					const bool program_changed = checkUseProgram(ob->materials[mat_index].shader_prog.ptr()); // TODO: use sorting for these draws
					if(program_changed)
						setSharedUniformsForProg(*ob->materials[mat_index].shader_prog, view_matrix, proj_matrix);
					drawBatch(*ob, ob->materials[mat_index], *ob->materials[mat_index].shader_prog, mesh_data, mesh_data.batches[z], /*batch_index=*/z); // Draw primitives for the given material
				}
			}
		}

		flushDrawCommandsAndUnbindPrograms();
	}

	endGPUSection(GPUSection_AlwaysVisibleObs);
}


// Draws the batches with MATERIAL_ALPHA_PUNCH_THROUGH_BITFLAG set, which drawNonTransparentMaterialBatches() skipped.  These are
// ordinary opaque batches, just drawn last, after the alpha-tested materials.  They write alpha zero, so that the WebGL canvas is
// transparent where they are, and an HTML element positioned under the canvas shows through - see BrowserVidPlayer in Substrata.
void OpenGLEngine::drawAlphaPunchThroughObjects(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	if(!current_scene->alpha_punch_through_objects.empty())
	{
		assertCurrentProgramIsZero();
		DebugGroup debug_group("drawAlphaPunchThroughObjects()");
		TracyGpuZone("drawAlphaPunchThroughObjects");
		ZoneScopedN("Draw alpha punch-through"); // Tracy profiler

		uint32 current_prog_index_and_face_culling = SHIFTED_CULL_BACKFACE_BITS | 1000000;
		glEnable(GL_CULL_FACE);
		glCullFace(GL_BACK);

		for(auto it = current_scene->alpha_punch_through_objects.begin(); it != current_scene->alpha_punch_through_objects.end(); ++it)
		{
			const GLObject* const ob = it->getPointer();
			if(AABBIntersectsFrustum(current_scene->frustum_clip_planes, current_scene->num_frustum_clip_planes, current_scene->frustum_aabb, ob->aabb_ws))
			{
				const size_t ob_batch_draw_info_size                  = ob->batch_draw_info.size();
				const GLObjectBatchDrawInfo* const ob_batch_draw_info = ob->batch_draw_info.data();

				bindMeshData(*ob); // Bind the mesh data, which is the same for all batches.

				for(uint32 z = 0; z < ob_batch_draw_info_size; ++z)
				{
					const uint32 prog_index_and_flags = ob_batch_draw_info[z].program_index_and_flags;

					// An object can have a mix of materials, only draw the punch-through ones here.
					if((prog_index_and_flags & (PROGRAM_FINISHED_BUILDING_BITFLAG | MATERIAL_ALPHA_PUNCH_THROUGH_BITFLAG)) == (PROGRAM_FINISHED_BUILDING_BITFLAG | MATERIAL_ALPHA_PUNCH_THROUGH_BITFLAG))
					{
						const uint32 prog_index_and_face_culling = ob_batch_draw_info[z].getProgramIndexAndFaceCulling();
						if(prog_index_and_face_culling != current_prog_index_and_face_culling)
						{
							if(use_multi_draw_indirect)
								submitBufferedDrawCommands(); // Flush existing draw commands

							const uint32 face_culling = prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK;
							if(face_culling != (current_prog_index_and_face_culling & ISOLATE_FACE_CULLING_MASK))
								setFaceCulling(face_culling);

							const uint32 prog_index = prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK;
							if(prog_index != (current_prog_index_and_face_culling & ISOLATE_PROG_INDEX_MASK))
							{
								const OpenGLProgram* prog = this->prog_vector[prog_index].ptr();
								prog->useProgram();
								current_bound_prog = prog;
								current_bound_prog_index = prog_index;
								current_uniforms_ob = NULL; // Program has changed, so we need to set object uniforms for the current program.
								setSharedUniformsForProg(*prog, view_matrix, proj_matrix);
							}

							current_prog_index_and_face_culling = prog_index_and_face_culling;
						}

						drawBatchWithDenormalisedData(*ob, ob_batch_draw_info[z], z);
					}
				}
			}
		}

		flushDrawCommandsAndUnbindPrograms();

		glDisable(GL_CULL_FACE); // Restore
	}

	endGPUSection(GPUSection_AlphaPunchThroughObs);
}


// To Draw outlines around selected object(s):
// * Draw object with flat uniform shading to a render frame buffer.
// * Make render buffer a texture
// * Draw a quad over the main viewport, using a shader that does a Sobel filter, to detect the edges.  write to another frame buffer.
// * Draw another quad using the edge texture, blending a green colour into the final frame buffer on the edge.
void OpenGLEngine::generateOutlineTexture(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	if(!selected_objects.empty() && current_scene->render_to_main_render_framebuffer) // Only do when render_to_main_render_framebuffer is true, to avoid constantly reallocing outline textures as viewport size changes.
	{
		assertCurrentProgramIsZero();
		DebugGroup debug_group("generateOutlineTexture()");
	
		// Make outline textures if they have not been created, or are the wrong size.
		if(current_scene->outline_solid_tex.isNull() || current_scene->outline_solid_tex->xRes() != myMax<size_t>(16, current_scene->viewport_w) || current_scene->outline_solid_tex->yRes() != myMax<size_t>(16, current_scene->viewport_h))
		{
			current_scene->buildOutlineTextures(this);
		}
		outline_edge_mat.albedo_texture = current_scene->outline_edge_tex;

		// -------------------------- Stage 1: draw flat selected objects. --------------------
		current_scene->outline_solid_framebuffer->bindForDrawing();
		current_scene->outline_solid_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer (not normal buffer)
		glViewport(0, 0, (GLsizei)current_scene->outline_solid_tex->xRes(), (GLsizei)current_scene->outline_solid_tex->yRes()); // Make viewport same size as texture.
		glClearColor(0.f, 0.f, 0.f, 1.f);
		glClearDepthf(use_reverse_z ? 0.0f : 1.f); // For reversed-z, the 'far' z value is 0, instead of 1.
		glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);

		for(auto i = selected_objects.begin(); i != selected_objects.end(); ++i)
		{
			const GLObject* const ob = *i;
			if(AABBIntersectsFrustum(current_scene->frustum_clip_planes, current_scene->num_frustum_clip_planes, current_scene->frustum_aabb, ob->aabb_ws))
			{
				const OpenGLMeshRenderData& mesh_data = *ob->mesh_data;

				const OpenGLProgram* use_prog = mesh_data.usesSkinning() ? outline_prog_with_skinning.ptr() : outline_prog_no_skinning.ptr();

				const bool program_changed = checkUseProgram(use_prog);
				if(program_changed)
					setSharedUniformsForProg(*use_prog, view_matrix, proj_matrix);
				bindMeshData(*ob); // Bind the mesh data, which is the same for all batches.
				for(uint32 z = 0; z < mesh_data.batches.size(); ++z)
					drawBatch(*ob, outline_solid_mat, *use_prog, mesh_data, mesh_data.batches[z], /*batch_index=*/z); // Draw object with outline_mat.
			}
		}

		// ------------------- Stage 2: Extract edges with Sobel filter---------------------
		// Shader reads from outline_solid_tex, writes to outline_edge_tex.
		current_scene->outline_edge_framebuffer->bindForDrawing();
		glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.

		checkUseProgram(edge_extract_prog.ptr());

		// Position quad to cover viewport
		const Matrix4f ob_to_world_matrix = Matrix4f::scaleMatrix(2.f, 2.f, 1.f) * Matrix4f::translationMatrix(Vec4f(-0.5f, -0.5f, 0, 0));

		bindMeshData(*outline_quad_meshdata);
		assert(outline_quad_meshdata->batches.size() == 1);

		{
			bindTextureUnitToSampler(*current_scene->outline_solid_tex, /*texture_unit_index=*/0, /*sampler_uniform_location=*/edge_extract_tex_location);

			glUniformMatrix4fv(edge_extract_prog->model_matrix_loc, 1, false, ob_to_world_matrix.e);
			glUniform4fv(edge_extract_col_location, 1, outline_colour.x);
			glUniform1f(edge_extract_line_width_location, this->outline_width_px);
				
			drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)outline_quad_meshdata->batches[0].num_indices, outline_quad_meshdata->getIndexType(), (void*)outline_quad_meshdata->getBatch0IndicesTotalBufferOffset(), 
				outline_quad_meshdata->vbo_handle.base_vertex);

			unbindTextureFromTextureUnit(*current_scene->outline_solid_tex, /*texture_unit_index=*/0);
		}

		OpenGLProgram::useNoPrograms();

		glDepthMask(GL_TRUE); // Restore writing to z-buffer.

		glViewport(0, 0, current_scene->viewport_w, current_scene->viewport_h); // Restore viewport
	}

	endGPUSection(GPUSection_OutlineTexture);
}


void OpenGLEngine::drawOutlinesAroundSelectedObjects()
{
	// At this stage the outline texture has been generated in outline_edge_tex.  So we will just blend it over the current frame.
	if(!selected_objects.empty() && current_scene->render_to_main_render_framebuffer)
	{
		assertCurrentProgramIsZero();
		DebugGroup debug_group("drawOutlinesAroundSelectedObjects()");

		current_scene->main_render_framebuffer->bindForDrawing();
		assert(current_scene->main_render_framebuffer->getAttachedRenderBufferName(GL_COLOR_ATTACHMENT0) == current_scene->main_colour_renderbuffer->buffer_name);
		current_scene->main_render_framebuffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer (not normal buffer)

		glEnable(GL_BLEND);
		glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
		glDepthMask(GL_FALSE); // Don't write to z-buffer
		glDisable(GL_DEPTH_TEST); // Disable depth testing

		// Position quad to cover viewport
		const float use_z = 0.5f; // Use a z value that will be in the clip volume for both default and reverse z.
		const Matrix4f ob_to_world_matrix = Matrix4f::scaleMatrix(2.f, 2.f, 1.f) * Matrix4f::translationMatrix(Vec4f(-0.5, -0.5, use_z, 0));

		const OpenGLMeshRenderData& mesh_data = *outline_quad_meshdata;
		bindMeshData(mesh_data); // Bind the mesh data, which is the same for all batches.
		for(uint32 z = 0; z < mesh_data.batches.size(); ++z)
		{
			const OpenGLMaterial& opengl_mat = outline_edge_mat;

			assert(opengl_mat.shader_prog.getPointer() == this->overlay_prog.getPointer());

			checkUseProgram(opengl_mat.shader_prog.ptr());

			glUniform4f(overlay_diffuse_colour_location, 1, 1, 1, 1);
			glUniformMatrix4fv(opengl_mat.shader_prog->model_matrix_loc, 1, false, /*ob->*/ob_to_world_matrix.e);
			const int overlay_flags = 
				(opengl_mat.albedo_texture              ? OVERLAY_HAVE_TEXTURE_FLAG        : 0) |
				(opengl_mat.overlay_target_is_nonlinear ? OVERLAY_TARGET_IS_NONLINEAR_FLAG : 0) |
				(opengl_mat.overlay_show_just_tex_rgb   ? OVERLAY_SHOW_JUST_TEX_RGB_FLAG   : 0) |
				(opengl_mat.overlay_show_just_tex_w     ? OVERLAY_SHOW_JUST_TEX_W_FLAG     : 0);
			glUniform1i(this->overlay_flags_location, overlay_flags);

			const Matrix3f identity = Matrix3f::identity();
			glUniformMatrix3fv(overlay_texture_matrix_location, /*count=*/1, /*transpose=*/false, identity.e);

			bindTextureUnitToSampler(*opengl_mat.albedo_texture, /*texture_unit_index=*/0, /*sampler_uniform_location=*/overlay_diffuse_tex_location);
				
			drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)mesh_data.batches[0].num_indices, mesh_data.getIndexType(), (void*)mesh_data.getBatch0IndicesTotalBufferOffset(), mesh_data.vbo_handle.base_vertex);

			unbindTextureFromTextureUnit(*opengl_mat.albedo_texture, /*texture_unit_index=*/0);
		}

		flushDrawCommandsAndUnbindPrograms();

		glEnable(GL_DEPTH_TEST); // Restore depth testing
		glDepthMask(GL_TRUE); // Restore
		glDisable(GL_BLEND);
	}

	endGPUSection(GPUSection_Outlines);
}


void OpenGLEngine::drawUIOverlayObjects(const Matrix4f& reverse_z_matrix)
{
	assertCurrentProgramIsZero();
	DebugGroup debug_group("drawUIOverlayObjects()");
	TracyGpuZone("drawUIOverlayObjects");

	if(query_profiling_enabled && current_scene->collect_stats && time_individual_passes && draw_overlays_gpu_timer->isIdle())
		draw_overlays_gpu_timer->beginTimerQuery();

	// Bind requested target frame buffer as output buffer
	if(this->target_frame_buffer)
	{
		this->target_frame_buffer->bindForDrawing();
		this->target_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0); // Just draw to colour buffer, not normal buffer.
	}
	else
		glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0); // Bind to default frame buffer and use the draw buffer already set already for it.

	glEnable(GL_BLEND);

	// For web rendering, where we have a framebuffer with alpha, and the OpenGL canvas is composited over another element, the standard glBlendFunc(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA);
	// doesn't work well because you end up with a framebuffer with alpha < 1 where the UI is rendered over an opaque element, whereas we want alpha to be 1 in that case.
	// So use glBlendFuncSeparate

	//glBlendFunc(/*source (incoming) factor=*/GL_SRC_ALPHA, /*destination factor=*/GL_ONE_MINUS_SRC_ALPHA);
	glBlendFuncSeparate(/*source (incoming) RGB factor=*/GL_SRC_ALPHA, /*destination RGB factor=*/GL_ONE_MINUS_SRC_ALPHA, /*src alpha factor=*/GL_ONE, /*dest alpha factor=*/GL_ONE);

	// Instead of using the depth buffer, use the Painter's algorithm - draw objects from far to near.
	glDisable(GL_DEPTH_TEST); // Disable depth testing
	glDepthMask(GL_FALSE); // Don't write to depth buffer

	// Sort overlay objects into descending z order, then we draw from back to front (descending z order).
	// Note that z=-1 is the near clip plane, z=1 is the far clip plane
	temp_obs.resizeNoCopy(current_scene->overlay_objects.size());
	size_t q = 0;
	for(auto it = current_scene->overlay_objects.begin(); it != current_scene->overlay_objects.end(); ++it)
	{
		const OverlayObject* ob = it->ptr();
		if(ob->draw) // Only sort objects we are actually drawing.
			temp_obs[q++] = ob;
	}
	temp_obs.resize(q);
	std::sort(temp_obs.begin(), temp_obs.end(), OverlayObjectZComparator());

	/*for(size_t i=0; i<temp_obs.size(); ++i)
	{
		conPrint("overlay temp_obs[" + toString(i) + "]: z: " + toString(temp_obs[i]->ob_to_world_matrix.e[14]));
		assert(isFinite(temp_obs[i]->ob_to_world_matrix.e[14]));
	}*/

	for(size_t i=0; i<temp_obs.size(); ++i)
	{
		const OverlayObject* const ob = temp_obs[i];
		const OpenGLMeshRenderData& mesh_data = *ob->mesh_data;
		bindMeshData(mesh_data); // Bind the mesh data, which is the same for all batches.
		for(uint32 z = 0; z < mesh_data.batches.size(); ++z)
		{
			const OpenGLMaterial& opengl_mat = ob->material;

			assert(opengl_mat.shader_prog.getPointer() == this->overlay_prog.getPointer());

			checkUseProgram(opengl_mat.shader_prog.ptr());

			glUniform4f(overlay_diffuse_colour_location, opengl_mat.albedo_linear_rgb.r, opengl_mat.albedo_linear_rgb.g, opengl_mat.albedo_linear_rgb.b, opengl_mat.alpha);

			const Matrix4f ob_to_cam = reverse_z_matrix * current_scene->overlay_world_to_camera_space_matrix * ob->ob_to_world_matrix;

			glUniformMatrix4fv(opengl_mat.shader_prog->model_matrix_loc, 1, false, ob_to_cam.e);
			const int overlay_flags = 
				(opengl_mat.albedo_texture              ? OVERLAY_HAVE_TEXTURE_FLAG        : 0) |
				(opengl_mat.overlay_target_is_nonlinear ? OVERLAY_TARGET_IS_NONLINEAR_FLAG : 0) |
				(opengl_mat.overlay_show_just_tex_rgb   ? OVERLAY_SHOW_JUST_TEX_RGB_FLAG   : 0) |
				(opengl_mat.overlay_show_just_tex_w     ? OVERLAY_SHOW_JUST_TEX_W_FLAG     : 0);
			glUniform1i(this->overlay_flags_location, overlay_flags);

			glUniform2f(overlay_clip_min_coords_location, ob->clip_region.getMin().x, ob->clip_region.getMin().y);
			glUniform2f(overlay_clip_max_coords_location, ob->clip_region.getMax().x, ob->clip_region.getMax().y);

			if(opengl_mat.albedo_texture)
			{
				const GLfloat tex_elems[9] = {
					opengl_mat.tex_matrix.e[0], opengl_mat.tex_matrix.e[2], 0,
					opengl_mat.tex_matrix.e[1], opengl_mat.tex_matrix.e[3], 0,
					opengl_mat.tex_translation.x, opengl_mat.tex_translation.y, 1
				};
				glUniformMatrix3fv(overlay_texture_matrix_location, /*count=*/1, /*transpose=*/false, tex_elems);

				bindTextureUnitToSampler(*opengl_mat.albedo_texture, /*texture_unit_index=*/0, /*sampler_uniform_location=*/overlay_diffuse_tex_location);
			}
			else
				bindTextureUnitToSampler(*this->dummy_black_tex, /*texture_unit_index=*/0, /*sampler_uniform_location=*/overlay_diffuse_tex_location); // Mac complains if no texture is bound, so bind dummy tex.
				
			drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)mesh_data.batches[0].num_indices, mesh_data.getIndexType(), (void*)mesh_data.getBatch0IndicesTotalBufferOffset(), mesh_data.vbo_handle.base_vertex);
		}
	}

	unbindTextureFromTextureUnit(GL_TEXTURE_2D, /*texture_unit_index=*/0);


	flushDrawCommandsAndUnbindPrograms();

	glEnable(GL_DEPTH_TEST); // Restore depth testing
	glDepthMask(GL_TRUE); // Restore depth buffer writes
	glDisable(GL_BLEND);

	if(query_profiling_enabled && draw_overlays_gpu_timer->isRunning())
		draw_overlays_gpu_timer->endTimerQuery();

	endGPUSection(GPUSection_UIOverlays);
}


void OpenGLEngine::drawAuroraTex()
{
	DebugGroup debug_group("drawAuroraTex()");
	TracyGpuZone("drawAuroraTex");

	OpenGLProgram::useNoPrograms(); // Unbind any programs before we start changing framebuffer and z-buffer options.

	const int AURORA_TEX_W = 512;
	if(aurora_tex.isNull())
	{
		aurora_tex = new OpenGLTexture(AURORA_TEX_W, AURORA_TEX_W, /*opengl_engine=*/this,
			ArrayRef<uint8>(NULL, 0),
			OpenGLTextureFormat::Format_RGB_Linear_Uint8,
			OpenGLTexture::Filtering_Bilinear
		);

		bindTextureToTextureUnit(*this->aurora_tex, /*texture_unit_index=*/AURORA_TEXTURE_UNIT_INDEX);
	}

	if(aurora_tex_frame_buffer.isNull())
	{
		aurora_tex_frame_buffer = new FrameBuffer();
		aurora_tex_frame_buffer->attachTexture(*aurora_tex, GL_COLOR_ATTACHMENT0);

		if(!aurora_tex_frame_buffer->isComplete())
		{
			conPrint("Error: drawAuroraTex(): framebuffer is not complete.");
			assert(0);
		}

		// Add overlay quad showing texture, for debugging
		if(false)
		{
			OverlayObjectRef tex_preview_overlay_ob =  new OverlayObject();
			tex_preview_overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-1, -1, -0.999f) * Matrix4f::scaleMatrix(0.5f, 0.5f, 1);
			tex_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
			tex_preview_overlay_ob->material.albedo_texture = aurora_tex;
			tex_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
			addOverlayObject(tex_preview_overlay_ob);
		}
	}

	glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.
	glDisable(GL_DEPTH_TEST); // Don't depth test

	bindMeshData(*unit_quad_meshdata);
	assert(unit_quad_meshdata->batches.size() == 1);

	aurora_tex_frame_buffer->bindForDrawing();
		
	glViewport(0, 0, AURORA_TEX_W, AURORA_TEX_W); // Set viewport to target texture size

	draw_aurora_tex_prog->useProgram();

#if EMSCRIPTEN
	// There seems to be an Emscripten bug where sometimes the uniform value gets changed.  Just set it every frame as a workaround.
	glUniform1i(draw_aurora_tex_prog->uniform_locations.fbm_tex_location, FBM_TEXTURE_UNIT_INDEX);
#endif
	bindTextureToTextureUnit(*this->fbm_tex, FBM_TEXTURE_UNIT_INDEX);

	drawElementsBaseVertex(GL_TRIANGLES, (GLsizei)unit_quad_meshdata->batches[0].num_indices, unit_quad_meshdata->getIndexType(), (void*)unit_quad_meshdata->getBatch0IndicesTotalBufferOffset(), 
		unit_quad_meshdata->vbo_handle.base_vertex); // Draw quad


	OpenGLProgram::useNoPrograms();

	glEnable(GL_DEPTH_TEST); // Restore depth testing
	glDepthMask(GL_TRUE); // Restore depth buffer writes
}


Reference<OpenGLMeshRenderData> OpenGLEngine::getLineMeshData() { return line_meshdata; } // A line from (0, 0, 0) to (1, 0, 0)
Reference<OpenGLMeshRenderData> OpenGLEngine::getSphereMeshData() { return sphere_meshdata; }
Reference<OpenGLMeshRenderData> OpenGLEngine::getCubeMeshData() { return cube_meshdata; } // Bottom left corner will be at origin, opposite corner will lie at (1, 1, 1)
Reference<OpenGLMeshRenderData> OpenGLEngine::getUnitQuadMeshData() { return unit_quad_meshdata; } // A quad from (0, 0, 0) to (1, 1, 0)


Reference<OpenGLMeshRenderData> OpenGLEngine::getCylinderMesh() // A cylinder from (0,0,0), to (0,0,1) with radius 1;
{
	if(cylinder_meshdata.isNull())
		cylinder_meshdata = MeshPrimitiveBuilding::makeCylinderMesh(*vert_buf_allocator, /*end caps=*/true);
	return cylinder_meshdata;
}


Matrix4f OpenGLEngine::arrowObjectTransform(const Vec4f& startpos, const Vec4f& endpos, float radius_scale)
{
	// We want to map the vector (1,0,0) to endpos-startpos.
	// We want to map the point (0,0,0) to startpos.
	assert(startpos[3] == 1.f);
	assert(endpos[3] == 1.f);

	const Vec4f dir = endpos - startpos;
	const Vec4f col1 = normalise(std::fabs(normalise(dir)[2]) > 0.5f ? crossProduct(dir, Vec4f(1,0,0,0)) : crossProduct(dir, Vec4f(0,0,1,0))) * radius_scale;
	const Vec4f col2 = normalise(crossProduct(dir, col1)) * radius_scale;

	Matrix4f m;
	m.setColumn(0, dir);
	m.setColumn(1, col1);
	m.setColumn(2, col2);
	m.setColumn(3, startpos);
	return m;
}


GLObjectRef OpenGLEngine::makeArrowObject(const Vec4f& startpos, const Vec4f& endpos, const Colour4f& col, float radius_scale)
{
	GLObjectRef ob = allocateObject();

	ob->ob_to_world_matrix = arrowObjectTransform(startpos, endpos, radius_scale);

	if(arrow_meshdata.isNull())
		arrow_meshdata = MeshPrimitiveBuilding::make3DArrowMesh(*vert_buf_allocator);
	ob->mesh_data = arrow_meshdata;
	ob->materials.resize(1);
	ob->materials[0].albedo_linear_rgb = toLinearSRGB(Colour3f(col[0], col[1], col[2]));
	return ob;
}


Matrix4f OpenGLEngine::AABBObjectTransform(const Vec4f& min_os, const Vec4f& max_os)
{
	const Vec4f span = max_os - min_os;

	Matrix4f m;
	m.setColumn(0, Vec4f(span[0], 0, 0, 0));
	m.setColumn(1, Vec4f(0, span[1], 0, 0));
	m.setColumn(2, Vec4f(0, 0, span[2], 0));
	m.setColumn(3, min_os); // set origin

	return m;
}


GLObjectRef OpenGLEngine::makeAABBObject(const Vec4f& min_, const Vec4f& max_, const Colour4f& col)
{
	GLObjectRef ob = allocateObject();

	ob->ob_to_world_matrix = AABBObjectTransform(min_, max_);

	ob->mesh_data = cube_meshdata;
	ob->materials.resize(1);
	ob->materials[0].albedo_linear_rgb = toLinearSRGB(Colour3f(col[0], col[1], col[2]));
	ob->materials[0].alpha = col[3];
	ob->materials[0].transparent = col[3] < 1.f;
	return ob;
}


GLObjectRef OpenGLEngine::makeCuboidEdgeAABBObject(const Vec4f& min_, const Vec4f& max_, const Colour4f& col, float edge_width_scale)
{
	GLObjectRef ob = allocateObject();

	ob->ob_to_world_matrix = Matrix4f::translationMatrix(min_);

	const Vec4f span = max_ - min_;
	const float edge_width = myMin(1.f, span[0] * edge_width_scale);
	ob->mesh_data = MeshPrimitiveBuilding::makeCuboidEdgeAABBMesh(*vert_buf_allocator, span, edge_width);
	ob->materials.resize(1);
	ob->materials[0].albedo_linear_rgb = toLinearSRGB(Colour3f(col[0], col[1], col[2]));
	ob->materials[0].alpha = col[3];
	ob->materials[0].transparent = col[3] < 1.f;
	return ob;
}


GLObjectRef OpenGLEngine::makeSphereObject(float radius, const Colour4f& col)
{
	GLObjectRef ob = allocateObject();

	ob->ob_to_world_matrix = Matrix4f::uniformScaleMatrix(radius);

	ob->mesh_data = sphere_meshdata;
	ob->materials.resize(1);
	ob->materials[0].albedo_linear_rgb = toLinearSRGB(Colour3f(col[0], col[1], col[2]));
	ob->materials[0].alpha = col[3];
	ob->materials[0].transparent = col[3] < 1.f;
	ob->materials[0].simple_double_sided = true;
	return ob;
}


GLObjectRef OpenGLEngine::makeCylinderObject(float radius, const Colour4f& col)
{
	GLObjectRef ob = allocateObject();

	ob->ob_to_world_matrix = Matrix4f::uniformScaleMatrix(radius);

	ob->mesh_data = getCylinderMesh();
	ob->materials.resize(1);
	ob->materials[0].albedo_linear_rgb = toLinearSRGB(Colour3f(col[0], col[1], col[2]));
	ob->materials[0].alpha = col[3];
	ob->materials[0].transparent = col[3] < 1.f;
	return ob;
}


Reference<OpenGLMeshRenderData> OpenGLEngine::buildMeshRenderData(VertexBufferAllocator& allocator, const js::Vector<Vec3f, 16>& vertices, const js::Vector<Vec3f, 16>& normals, const js::Vector<Vec2f, 16>& uvs, const js::Vector<uint32, 16>& indices)
{
	return GLMeshBuilding::buildMeshRenderData(allocator, vertices, normals, uvs, indices);
}


std::string MeshDataLoadingProgress::summaryString() const
{ 
	return "vert data: " + toString(vert_next_i) + " / " + toString(vert_total_size_B) + " B, index data: " + toString(index_next_i) + "/" + toString(index_total_size_B) + " B";
}


void OpenGLEngine::initialiseMeshDataLoadingProgress(OpenGLMeshRenderData& data, MeshDataLoadingProgress& loading_progress)
{
	ZoneScoped; // Tracy profiler
	loading_progress.vert_next_i = 0;
	loading_progress.index_next_i = 0;

	if(data.batched_mesh.nonNull())
	{
		loading_progress.vert_total_size_B = data.batched_mesh->vertex_data.dataSizeBytes();
		loading_progress.index_total_size_B = data.batched_mesh->index_data.dataSizeBytes();
	}
	else
	{
		loading_progress.vert_total_size_B = data.vert_data.dataSizeBytes();

		if(!data.vert_index_buffer_uint8.empty())
			loading_progress.index_total_size_B = data.vert_index_buffer_uint8.dataSizeBytes();
		else if(!data.vert_index_buffer_uint16.empty())
			loading_progress.index_total_size_B = data.vert_index_buffer_uint16.dataSizeBytes();
		else
			loading_progress.index_total_size_B = data.vert_index_buffer.dataSizeBytes();
	}

	assert(loading_progress.vert_total_size_B > 0);
	assert(loading_progress.index_total_size_B > 0);
}


void OpenGLEngine::partialLoadOpenGLMeshDataIntoOpenGL(VertexBufferAllocator& allocator, OpenGLMeshRenderData& data, MeshDataLoadingProgress& loading_progress, size_t& total_bytes_uploaded_in_out, size_t max_total_upload_bytes)
{
	ZoneScoped; // Tracy profiler
	assert(!loading_progress.done());

	const size_t max_chunk_size = max_total_upload_bytes;

	if(!data.vbo_handle.valid())
		data.vbo_handle = allocator.allocateVertexDataSpace(data.vertex_spec.vertStride(), /*data=*/NULL, loading_progress.vert_total_size_B); // Just allocate the buffer, don't upload

	if(!data.indices_vbo_handle.valid()) // loading_progress.index_next_i == 0)
	{
		data.indices_vbo_handle = allocator.allocateIndexDataSpace(/*data=*/NULL, loading_progress.index_total_size_B); // Just allocate the buffer, don't upload

		allocator.getOrCreateAndAssignVAOForMesh(data, data.vertex_spec);
	}
		

	if(data.batched_mesh.nonNull())
	{
		assert(loading_progress.vert_total_size_B == data.batched_mesh->vertex_data.dataSizeBytes());
		assert(loading_progress.index_total_size_B == data.batched_mesh->index_data.dataSizeBytes());

		// Upload a chunk of vertex data, if not finished uploading it already.
		if(loading_progress.vert_next_i < loading_progress.vert_total_size_B)
		{
			const size_t chunk_size = myMin(max_chunk_size, loading_progress.vert_total_size_B - loading_progress.vert_next_i);
			data.vbo_handle.vbo->updateData(/*offset=*/data.vbo_handle.offset + loading_progress.vert_next_i, /*data=*/data.batched_mesh->vertex_data.data() + loading_progress.vert_next_i, 
				/*data_size=*/chunk_size);
			loading_progress.vert_next_i += chunk_size;
			total_bytes_uploaded_in_out += chunk_size;
		}
		else
		{
			// Upload a chunk of index data, if not finished uploading it already.
			if(loading_progress.index_next_i < loading_progress.index_total_size_B)
			{
				const size_t chunk_size = myMin(max_chunk_size, loading_progress.index_total_size_B - loading_progress.index_next_i);
				data.indices_vbo_handle.index_vbo->updateData(/*offset=*/data.indices_vbo_handle.offset + loading_progress.index_next_i, /*data=*/data.batched_mesh->index_data.data() + loading_progress.index_next_i, 
					/*data_size=*/chunk_size);
				loading_progress.index_next_i += chunk_size;
				total_bytes_uploaded_in_out += chunk_size;
			}
		}
	}
	else
	{
		// Upload a chunk of vertex data, if not finished uploading it already.
		if(loading_progress.vert_next_i < loading_progress.vert_total_size_B)
		{
			const size_t chunk_size = myMin(max_chunk_size, loading_progress.vert_total_size_B - loading_progress.vert_next_i);
			data.vbo_handle.vbo->updateData(/*offset=*/data.vbo_handle.offset + loading_progress.vert_next_i, data.vert_data.data() + loading_progress.vert_next_i, chunk_size);
			loading_progress.vert_next_i += chunk_size;
		}
		else
		{
			const uint8* src_data;
			if(!data.vert_index_buffer_uint8.empty())
			{
				src_data = data.vert_index_buffer_uint8.data();
			}
			else if(!data.vert_index_buffer_uint16.empty())
			{
				src_data = (const uint8*)data.vert_index_buffer_uint16.data();
			}
			else
			{
				src_data = (const uint8*)data.vert_index_buffer.data();
			}

			// Upload a chunk of index data, if not finished uploading it already.
			if(loading_progress.index_next_i < loading_progress.index_total_size_B)
			{
				const size_t chunk_size = myMin(max_chunk_size, loading_progress.index_total_size_B - loading_progress.index_next_i);
				data.indices_vbo_handle.index_vbo->updateData(/*offset=*/data.indices_vbo_handle.offset + loading_progress.index_next_i, src_data + loading_progress.index_next_i, chunk_size);
				loading_progress.index_next_i += chunk_size;
				total_bytes_uploaded_in_out += chunk_size;
			}
		}
	}

	if(loading_progress.done())
	{
		// Now that data has been uploaded, free the host buffers.
		data.vert_data.clearAndFreeMem();
		data.vert_index_buffer_uint8.clearAndFreeMem();
		data.vert_index_buffer_uint16.clearAndFreeMem();
		data.vert_index_buffer.clearAndFreeMem();

		data.batched_mesh = NULL;
	}
}


void OpenGLEngine::loadOpenGLMeshDataIntoOpenGL(VertexBufferAllocator& allocator, OpenGLMeshRenderData& data)
{
	// If we have a ref to a BatchedMesh, upload directly from it:
	if(data.batched_mesh.nonNull())
	{
		data.vbo_handle = allocator.allocateVertexDataSpace(data.vertex_spec.vertStride(), data.batched_mesh->vertex_data.data(), data.batched_mesh->vertex_data.dataSizeBytes());

		data.indices_vbo_handle = allocator.allocateIndexDataSpace(data.batched_mesh->index_data.data(), data.batched_mesh->index_data.dataSizeBytes());
	}
	else
	{
		data.vbo_handle = allocator.allocateVertexDataSpace(data.vertex_spec.vertStride(), data.vert_data.data(), data.vert_data.dataSizeBytes());

		if(!data.vert_index_buffer_uint8.empty())
		{
			data.indices_vbo_handle = allocator.allocateIndexDataSpace(data.vert_index_buffer_uint8.data(), data.vert_index_buffer_uint8.dataSizeBytes());
			assert(data.getIndexType() == GL_UNSIGNED_BYTE);
		}
		else if(!data.vert_index_buffer_uint16.empty())
		{
			data.indices_vbo_handle = allocator.allocateIndexDataSpace(data.vert_index_buffer_uint16.data(), data.vert_index_buffer_uint16.dataSizeBytes());
			assert(data.getIndexType() == GL_UNSIGNED_SHORT);
		}
		else
		{
			data.indices_vbo_handle = allocator.allocateIndexDataSpace(data.vert_index_buffer.data(), data.vert_index_buffer.dataSizeBytes());
			assert(data.getIndexType() == GL_UNSIGNED_INT);
		}
	}

	allocator.getOrCreateAndAssignVAOForMesh(data, data.vertex_spec);


	// Now that data has been uploaded, free the buffers.
	data.vert_data.clearAndFreeMem();
	data.vert_index_buffer_uint8.clearAndFreeMem();
	data.vert_index_buffer_uint16.clearAndFreeMem();
	data.vert_index_buffer.clearAndFreeMem();

	data.batched_mesh = NULL;
}


void OpenGLEngine::setStandardTextureUnitUniformsForProgram(const OpenGLProgram& program)
{
	program.useProgram(); // Bind program

	doSetStandardTextureUnitUniformsForBoundProgram(program);

	OpenGLProgram::useNoPrograms();
}


// Assumes program is bound.
void OpenGLEngine::doSetStandardTextureUnitUniformsForBoundProgram(const OpenGLProgram& program)
{
	glUniform1i(program.uniform_locations.diffuse_tex_location, DIFFUSE_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.dynamic_depth_tex_location, DEPTH_TEX_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.static_depth_tex_location, STATIC_DEPTH_TEX_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.cosine_env_tex_location, COSINE_ENV_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.probe_irradiance_tex_location, PROBE_IRRADIANCE_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.specular_env_tex_location, SPECULAR_ENV_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.blue_noise_tex_location, BLUE_NOISE_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.fbm_tex_location, FBM_TEXTURE_UNIT_INDEX);


	glUniform1i(program.uniform_locations.lightmap_tex_location, LIGHTMAP_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.metallic_roughness_tex_location, METALLIC_ROUGHNESS_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.emission_tex_location, EMISSION_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.backface_albedo_tex_location, BACKFACE_ALBEDO_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.transmission_tex_location, TRANSMISSION_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.normal_map_location, NORMAL_MAP_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.combined_array_tex_location, COMBINED_ARRAY_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.main_colour_texture_location, MAIN_COLOUR_COPY_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.main_normal_texture_location, MAIN_NORMAL_COPY_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.main_depth_texture_location, MAIN_DEPTH_COPY_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.cirrus_tex_location, CIRRUS_TEX_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.cloud_env_tex_location, CLOUD_ENV_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.cloud_shape_tex_location, CLOUD_SHAPE_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.cloud_detail_tex_location, CLOUD_DETAIL_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.caustic_tex_location, CAUSTIC_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.detail_tex_1_location, DETAIL_1_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.detail_tex_2_location, DETAIL_2_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.detail_tex_3_location, DETAIL_3_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.detail_normal_map_3_location, DETAIL_3_NORMAL_MAP_TEXTURE_UNIT_INDEX);
	
	glUniform1i(program.uniform_locations.aurora_tex_location, AURORA_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.ssao_tex_location, SSAO_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.ssao_specular_tex_location, SSAO_SPECULAR_TEXTURE_UNIT_INDEX);

	glUniform1i(program.uniform_locations.prepass_depth_tex_location,  PREPASS_DEPTH_TEXTURE_UNIT_INDEX);
	glUniform1i(program.uniform_locations.prepass_normal_tex_location, PREPASS_NORMAL_TEXTURE_UNIT_INDEX);

	//glUniform1i(program.uniform_locations.snow_ice_normal_map_location, SNOW_ICE_NORMAL_MAP_TEXTURE_UNIT_INDEX);
}


void OpenGLEngine::bindStandardShadowMappingDepthTextures()
{
	if(current_scene->shadow_mapping)
	{
		bindTextureToTextureUnit(*current_scene->shadow_mapping->dynamic_depth_tex, /*texture_unit_index=*/DEPTH_TEX_TEXTURE_UNIT_INDEX);
		if(current_scene->shadow_mapping->haveStaticDepthTextures())
			bindTextureToTextureUnit(*current_scene->shadow_mapping->static_depth_tex[current_scene->shadow_mapping->cur_static_depth_tex], /*texture_unit_index=*/STATIC_DEPTH_TEX_TEXTURE_UNIT_INDEX);
		else
			bindTextureToTextureUnit(*this->dummy_depth_tex, /*texture_unit_index=*/STATIC_DEPTH_TEX_TEXTURE_UNIT_INDEX);
	}
	else
	{
		bindTextureToTextureUnit(*this->dummy_depth_tex, /*texture_unit_index=*/DEPTH_TEX_TEXTURE_UNIT_INDEX);
		bindTextureToTextureUnit(*this->dummy_depth_tex, /*texture_unit_index=*/STATIC_DEPTH_TEX_TEXTURE_UNIT_INDEX);
	}
}


void OpenGLEngine::bindStandardTexturesToTextureUnits()
{
	bindStandardShadowMappingDepthTextures();

	if(cosine_env_tex)
	{
		bindTextureToTextureUnit(*this->cosine_env_tex,    /*texture_unit_index=*/COSINE_ENV_TEXTURE_UNIT_INDEX);
		bindTextureToTextureUnit(*this->specular_env_tex,  /*texture_unit_index=*/SPECULAR_ENV_TEXTURE_UNIT_INDEX);
	}
	if(irradianceProbesEnabled() && irradiance_probes->irradiance_tex.nonNull())
		bindTextureToTextureUnit(*irradiance_probes->irradiance_tex, /*texture_unit_index=*/PROBE_IRRADIANCE_TEXTURE_UNIT_INDEX);
	bindTextureToTextureUnit(*this->blue_noise_tex,    /*texture_unit_index=*/BLUE_NOISE_TEXTURE_UNIT_INDEX);
	bindTextureToTextureUnit(*this->fbm_tex,           /*texture_unit_index=*/FBM_TEXTURE_UNIT_INDEX);


	if(current_scene->main_colour_copy_texture)
	{
		bindTextureToTextureUnit(*current_scene->main_colour_copy_texture, /*texture_unit_index=*/MAIN_COLOUR_COPY_TEXTURE_UNIT_INDEX);
		bindTextureToTextureUnit(*current_scene->main_normal_copy_texture, /*texture_unit_index=*/MAIN_NORMAL_COPY_TEXTURE_UNIT_INDEX);
		bindTextureToTextureUnit(*current_scene->main_depth_copy_texture,  /*texture_unit_index=*/MAIN_DEPTH_COPY_TEXTURE_UNIT_INDEX);
	}

	if(cirrus_tex)
		bindTextureToTextureUnit(*this->cirrus_tex, /*texture_unit_index=*/CIRRUS_TEX_TEXTURE_UNIT_INDEX);

	if(cloud_env_texture)
		bindTextureToTextureUnit(*this->cloud_env_texture, /*texture_unit_index=*/CLOUD_ENV_TEXTURE_UNIT_INDEX);

	if(cloud_shape_tex)
	{
		bindTextureToTextureUnit(*this->cloud_shape_tex,  /*texture_unit_index=*/CLOUD_SHAPE_TEXTURE_UNIT_INDEX);
		bindTextureToTextureUnit(*this->cloud_detail_tex, /*texture_unit_index=*/CLOUD_DETAIL_TEXTURE_UNIT_INDEX);
	}

	if(water_caustics_texture.nonNull())
		bindTextureToTextureUnit(*water_caustics_texture, /*texture_unit_index=*/CAUSTIC_TEXTURE_UNIT_INDEX);


	//if(this->detail_tex[0])
	//	bindTextureToTextureUnit(*this->detail_tex[0], /*texture_unit_index=*/DETAIL_0_TEXTURE_UNIT_INDEX); // Not used in fragment shader currently
	if(this->detail_tex[1])
		bindTextureToTextureUnit(*this->detail_tex[1], /*texture_unit_index=*/DETAIL_1_TEXTURE_UNIT_INDEX);
	if(this->detail_tex[2])
		bindTextureToTextureUnit(*this->detail_tex[2], /*texture_unit_index=*/DETAIL_2_TEXTURE_UNIT_INDEX);
	if(this->detail_tex[3])
		bindTextureToTextureUnit(*this->detail_tex[3], /*texture_unit_index=*/DETAIL_3_TEXTURE_UNIT_INDEX); // Beach sand
	if(this->detail_normal_map[3])
		bindTextureToTextureUnit(*this->detail_normal_map[3], /*texture_unit_index=*/DETAIL_3_NORMAL_MAP_TEXTURE_UNIT_INDEX); // Beach sand normal map
	
	// NOTE: for now we will only use 1 detail heightmap (rock) in shader
	//if(this->detail_heightmap[0])
	//	bindTextureToTextureUnit(*this->detail_heightmap[0], /*texture_unit_index=*/DETAIL_HEIGHTMAP_TEXTURE_UNIT_INDEX); // Not used in fragment shader currently

	bindTextureToTextureUnit(aurora_tex ? *aurora_tex : *dummy_black_tex, /*texture_unit_index=*/AURORA_TEXTURE_UNIT_INDEX);

	// 15 textures bound before here
	
	bindTextureToTextureUnit(current_scene->blurred_ssao_texture ? *current_scene->blurred_ssao_texture : *dummy_black_tex, /*texture_unit_index=*/SSAO_TEXTURE_UNIT_INDEX);
	bindTextureToTextureUnit(current_scene->blurred_ssao_specular_texture ? *current_scene->blurred_ssao_specular_texture : *dummy_black_tex, /*texture_unit_index=*/SSAO_SPECULAR_TEXTURE_UNIT_INDEX);

	// Prepass colour is read via blurred_ssao_texture on SSAO_TEXTURE_UNIT_INDEX.

	if(current_scene->prepass_normal_texture)
		bindTextureToTextureUnit(*current_scene->prepass_normal_texture, PREPASS_NORMAL_TEXTURE_UNIT_INDEX);
	if(current_scene->ssao_depth_normal_texture)
		bindTextureToTextureUnit(*current_scene->ssao_depth_normal_texture, PREPASS_DEPTH_TEXTURE_UNIT_INDEX);
	else if(current_scene->prepass_depth_texture)
		bindTextureToTextureUnit(*current_scene->prepass_depth_texture, PREPASS_DEPTH_TEXTURE_UNIT_INDEX);

	//if(snow_ice_normal_map.nonNull())
	//	bindTextureToTextureUnit(*snow_ice_normal_map, /*texture_unit_index=*/SNOW_ICE_NORMAL_MAP_TEXTURE_UNIT_INDEX);

	//const int num_bound = getNumBoundTextures(/*max_texture_unit_index=*/PREPASS_DEPTH_TEXTURE_UNIT_INDEX);
	//printVar(num_bound);
}



void OpenGLEngine::setUniformsForPhongProg(const OpenGLMaterial& opengl_mat, [[maybe_unused]] const OpenGLMeshRenderData& mesh_data, PhongUniforms& uniforms) const
{
	ZoneScoped; // Tracy profiler

	uniforms.diffuse_colour      = Colour4f(opengl_mat.albedo_linear_rgb.r, opengl_mat.albedo_linear_rgb.g, opengl_mat.albedo_linear_rgb.b, opengl_mat.alpha);
	uniforms.transmission_colour = opengl_mat.transmission_albedo_linear_rgb;
	uniforms.emission_colour     = opengl_mat.emission_linear_rgb * opengl_mat.emission_scale;

	uniforms.texture_upper_left_matrix_col0.x = opengl_mat.tex_matrix.e[0];
	uniforms.texture_upper_left_matrix_col0.y = opengl_mat.tex_matrix.e[2];
	uniforms.texture_upper_left_matrix_col1.x = opengl_mat.tex_matrix.e[1];
	uniforms.texture_upper_left_matrix_col1.y = opengl_mat.tex_matrix.e[3];
	uniforms.texture_matrix_translation = opengl_mat.tex_translation;

	if(this->use_bindless_textures)
	{
		// Use dummy textures' handles for absent textures rather than 0, as accessing a 0 (invalid) handle is undefined behaviour.  On AMD it hangs the GPU, even though the shaders
		// only sample textures whose material flags are set, presumably because the compiler loads the texture descriptor regardless.  (NVIDIA tolerates 0 handles.)
		// The dummy textures must match the sampler types: sampler2D for most, sampler2DArray for combined_array_tex.
		const uint64 dummy_2d_handle    = dummy_black_tex      ->getBindlessTextureHandle();
		const uint64 dummy_array_handle = dummy_black_array_tex->getBindlessTextureHandle();

		uniforms.diffuse_tex            = opengl_mat.albedo_texture             ? opengl_mat.albedo_texture            ->getBindlessTextureHandle() : dummy_2d_handle;
		uniforms.metallic_roughness_tex = opengl_mat.metallic_roughness_texture ? opengl_mat.metallic_roughness_texture->getBindlessTextureHandle() : dummy_2d_handle;
		uniforms.lightmap_tex           = opengl_mat.lightmap_texture           ? opengl_mat.lightmap_texture          ->getBindlessTextureHandle() : dummy_2d_handle;
		uniforms.emission_tex           = opengl_mat.emission_texture           ? opengl_mat.emission_texture          ->getBindlessTextureHandle() : dummy_2d_handle;
		uniforms.backface_albedo_tex    = opengl_mat.backface_albedo_texture    ? opengl_mat.backface_albedo_texture   ->getBindlessTextureHandle() : dummy_2d_handle;
		uniforms.transmission_tex       = opengl_mat.transmission_texture       ? opengl_mat.transmission_texture      ->getBindlessTextureHandle() : dummy_2d_handle;
		uniforms.normal_map             = opengl_mat.normal_map                 ? opengl_mat.normal_map                ->getBindlessTextureHandle() : dummy_2d_handle;
		uniforms.combined_array_tex     = opengl_mat.combined_array_texture     ? opengl_mat.combined_array_texture    ->getBindlessTextureHandle() : dummy_array_handle;
	}

	
	assert(opengl_mat.uniform_flags == computeUniformFlagsForMat(opengl_mat, mesh_data)); // Check our cached flags are correct
	uniforms.flags						= opengl_mat.uniform_flags;

	uniforms.roughness					= opengl_mat.roughness;
	uniforms.fresnel_scale				= opengl_mat.fresnel_scale;
	uniforms.metallic_frac				= opengl_mat.metallic_frac;
	uniforms.begin_fade_out_distance	= opengl_mat.begin_fade_out_distance;
	uniforms.end_fade_out_distance		= opengl_mat.end_fade_out_distance;
	uniforms.materialise_lower_z		= opengl_mat.materialise_lower_z;
	uniforms.materialise_upper_z		= opengl_mat.materialise_upper_z;
	uniforms.materialise_start_time		= opengl_mat.materialise_start_time;
	uniforms.dopacity_dt				= opengl_mat.dopacity_dt;
}


#if !MULTIPLE_PHONG_UNIFORM_BUFS_SUPPORT
// Updates phong_uniform_buf_ob, unless it already has these contents.  Updating a uniform buffer for each draw call is slow with some drivers (e.g. AMD's), and consecutive batches often
// have the same material.  The uniforms should be zeroed before being set, so that padding doesn't make otherwise identical uniforms compare as different.
void OpenGLEngine::updatePhongUniformBuf(const PhongUniforms& uniforms)
{
	num_phong_uniform_buf_updates++;
	if(last_phong_uniforms_valid && (std::memcmp(&uniforms, &last_phong_uniforms, sizeof(PhongUniforms)) == 0))
	{
		num_phong_uniform_buf_updates_skipped++;
		return;
	}

	this->phong_uniform_buf_ob->updateData(/*dest offset=*/0, &uniforms, sizeof(PhongUniforms));
	last_phong_uniforms = uniforms;
	last_phong_uniforms_valid = true;
}
#endif


// Binds the material's textures to the phong texture units, skipping units that already have the texture bound, as consecutive batches often have the same
// textures, and each bind is a driver call.  The record of what's bound (bound_phong_textures) is invalidated at the start of each frame, and wherever
// else textures are bound to these units.
void OpenGLEngine::bindTexturesForPhongProg(const OpenGLMaterial& opengl_mat)
{
	assert(!this->use_bindless_textures);

	num_phong_texture_sets_bound++;
	bool all_already_bound = true;

	auto bindIfNotBound = [&](const Reference<OpenGLTexture>& texture, int texture_unit_index)
	{
		if(texture.nonNull())
		{
			const int i = texture_unit_index - DIFFUSE_TEXTURE_UNIT_INDEX;
			assert(i >= 0 && i < NUM_PHONG_TEXTURE_UNITS);
			if(bound_phong_textures[i] != texture.ptr())
			{
				bindTextureToTextureUnitRaw(*texture, texture_unit_index);
				bound_phong_textures[i] = texture.ptr();
				all_already_bound = false;
			}
		}
	};

	bindIfNotBound(opengl_mat.albedo_texture,             DIFFUSE_TEXTURE_UNIT_INDEX);
	bindIfNotBound(opengl_mat.lightmap_texture,           LIGHTMAP_TEXTURE_UNIT_INDEX);
	bindIfNotBound(opengl_mat.backface_albedo_texture,    BACKFACE_ALBEDO_TEXTURE_UNIT_INDEX);
	bindIfNotBound(opengl_mat.transmission_texture,       TRANSMISSION_TEXTURE_UNIT_INDEX);
	bindIfNotBound(opengl_mat.metallic_roughness_texture, METALLIC_ROUGHNESS_TEXTURE_UNIT_INDEX);
	bindIfNotBound(opengl_mat.emission_texture,           EMISSION_TEXTURE_UNIT_INDEX);
	bindIfNotBound(opengl_mat.normal_map,                 NORMAL_MAP_TEXTURE_UNIT_INDEX);
	bindIfNotBound(opengl_mat.combined_array_texture,     COMBINED_ARRAY_TEXTURE_UNIT_INDEX);

	if(all_already_bound)
		num_phong_texture_sets_already_bound++;
}


void OpenGLEngine::invalidatePhongTextureBindings()
{
	for(int i=0; i<NUM_PHONG_TEXTURE_UNITS; ++i)
		bound_phong_textures[i] = nullptr; // So the next bind to the unit will go ahead.
}


void OpenGLEngine::bindTextureToPhongTextureUnit(const OpenGLTexture& texture, int texture_unit_index)
{
	const int i = texture_unit_index - DIFFUSE_TEXTURE_UNIT_INDEX;
	assert(i >= 0 && i < NUM_PHONG_TEXTURE_UNITS);
	if(bound_phong_textures[i] != &texture)
	{
		bindTextureToTextureUnitRaw(texture, texture_unit_index);
		bound_phong_textures[i] = &texture;
	}
}


#define doCheck(v) assert(v)
// Something like assert() that we can use in non-debug mode when needed.
/*#define doCheck(v) _doCheck((v), (#v))
static void _doCheck(bool b, const char* message)
{
	if(!b)
		conPrint("!!!!!!!!!!!!!!!!! ERROR: " + std::string(message));
	assert(b);
}*/


// Set uniforms that are the same for every triangle batch this frame.
void OpenGLEngine::setSharedUniformsForProg(const OpenGLProgram& shader_prog, const Matrix4f& view_mat, const Matrix4f& proj_mat)
{
	ZoneScoped; // Tracy profiler

	if(shader_prog.view_matrix_loc >= 0)
	{
		glUniformMatrix4fv(shader_prog.view_matrix_loc, 1, false, view_mat.e);
		glUniformMatrix4fv(shader_prog.proj_matrix_loc, 1, false, proj_mat.e);
	}

	if(shader_prog.uses_phong_uniforms)
	{
		// Set blob shadows location data
		glUniform1i(shader_prog.uniform_locations.num_blob_positions_location, settings.ssao ? 0 : (int)current_scene->blob_shadow_locations.size()); // When SSAO is enabled, don't do blob shadows.

		if(current_scene->blob_shadow_locations.size() > 0) // Avoid call with count=0.  (this causes an error in Emscripten, and is unneeded)
			glUniform4fv(shader_prog.uniform_locations.blob_positions_location, (int)current_scene->blob_shadow_locations.size(), (const float*)current_scene->blob_shadow_locations.data());
	}

	// There seems to be an Emscripten bug where sometimes the uniform values gets changed.  Just set it every frame as a workaround.
#if EMSCRIPTEN
	doSetStandardTextureUnitUniformsForBoundProgram(shader_prog);
#endif

	// Check standard textures are correctly bound to standard texture units
	if(current_scene->shadow_mapping)
	{
		assert(getBoundTexture2D(DEPTH_TEX_TEXTURE_UNIT_INDEX)        == current_scene->shadow_mapping->dynamic_depth_tex->texture_handle);
		assert(getBoundTexture2D(STATIC_DEPTH_TEX_TEXTURE_UNIT_INDEX) == (current_scene->shadow_mapping->haveStaticDepthTextures()
			? current_scene->shadow_mapping->static_depth_tex[current_scene->shadow_mapping->cur_static_depth_tex]->texture_handle
			: this->dummy_depth_tex->texture_handle));
	}

	if(current_scene->main_colour_copy_texture)
	{
		assert(getBoundTexture2D(MAIN_COLOUR_COPY_TEXTURE_UNIT_INDEX) == current_scene->main_colour_copy_texture->texture_handle);
		assert(getBoundTexture2D(MAIN_NORMAL_COPY_TEXTURE_UNIT_INDEX) == current_scene->main_normal_copy_texture->texture_handle);
		assert(getBoundTexture2D(MAIN_DEPTH_COPY_TEXTURE_UNIT_INDEX)  == current_scene->main_depth_copy_texture->texture_handle);
	}

	if(cirrus_tex)
		assert(getBoundTexture2D(CIRRUS_TEX_TEXTURE_UNIT_INDEX) == cirrus_tex->texture_handle);
	if(aurora_tex)
		assert(getBoundTexture2D(AURORA_TEXTURE_UNIT_INDEX)     == aurora_tex->texture_handle);
	assert(getBoundTexture2D(BLUE_NOISE_TEXTURE_UNIT_INDEX) == blue_noise_tex->texture_handle);
	assert(getBoundTexture2D(FBM_TEXTURE_UNIT_INDEX)        == fbm_tex->texture_handle);

	if(current_scene->blurred_ssao_texture)
		assert(getBoundTexture2D(SSAO_TEXTURE_UNIT_INDEX) == current_scene->blurred_ssao_texture->texture_handle);

	if(current_scene->blurred_ssao_specular_texture)
		assert(getBoundTexture2D(SSAO_SPECULAR_TEXTURE_UNIT_INDEX) == current_scene->blurred_ssao_specular_texture->texture_handle);
}


void OpenGLEngine::drawBatch(const GLObject& ob, const OpenGLMaterial& opengl_mat, const OpenGLProgram& shader_prog_, const OpenGLMeshRenderData& mesh_data, const OpenGLBatch& batch, uint32 batch_index)
{
	const uint32 prim_start_offset_B = batch.prim_start_offset_B;
	const uint32 num_indices = batch.num_indices;

	if(num_indices == 0)
		return;

	const OpenGLProgram* shader_prog = &shader_prog_;

	// Set uniforms.  NOTE: Setting the uniforms manually in this way (switching on shader program) is obviously quite hacky.  Improve.

	// Set per-object vert uniforms.  Only do this if the current object has changed.
	if(&ob != current_uniforms_ob)
	{
		if(use_ob_and_mat_data_gpu_resident && shader_prog->supports_gpu_resident)
		{
			
		}
		else
		{
			if(shader_prog->per_ob_data_index_loc >= 0) // If the program reads per-object data from per_ob_vert_data_buffer, just tell it which object's data to use:
			{
				assert(ob.per_ob_vert_data_index >= 0);
				glUniform1i(shader_prog->per_ob_data_index_loc, ob.per_ob_vert_data_index);
			}
			else if(shader_prog->uses_vert_uniform_buf_obs)
			{
				PerObjectVertUniforms uniforms;
				uniforms.model_matrix = ob.ob_to_world_matrix;
				uniforms.normal_matrix = ob.ob_to_world_normal_matrix;
				for(int i=0; i<GLObject::MAX_NUM_LIGHT_INDICES; ++i)
					uniforms.light_indices[i] = ob.light_indices[i];
				uniforms.depth_draw_depth_bias = ob.depth_draw_depth_bias;
				uniforms.model_matrix_upper_left_det = ob.ob_to_world_matrix_determinant;
				uniforms.uv0_scale = ob.mesh_data->uv0_scale;
				uniforms.uv1_scale = ob.mesh_data->uv1_scale;
				uniforms.dequantise_scale = ob.dequantise_scale;
				uniforms.dequantise_translation = ob.dequantise_translation;
				this->per_object_vert_uniform_buf_ob->updateData(/*dest offset=*/0, &uniforms, sizeof(PerObjectVertUniforms));
			}

			if(shader_prog->uses_skinning)
			{
				assert(mesh_data.usesSkinning());
				assert(ob.joint_matrices.size() > 0);

				// The joint_matrix uniform array has 256 elems, don't upload more than that.
				const size_t num_joint_matrices_to_upload = myMin<size_t>(max_num_joint_matrices_per_ob, ob.joint_matrices.size()); 
				this->joint_matrices_buf_ob->updateData(/*dest offset=*/0, /*src data=*/ob.joint_matrices[0].e, /*src size=*/num_joint_matrices_to_upload * sizeof(Matrix4f));
			}
		}

		current_uniforms_ob = &ob;
	}

	if(use_ob_and_mat_data_gpu_resident && shader_prog->supports_gpu_resident)
	{
		// Nothing to do here if using MDI

		if(!use_multi_draw_indirect)
		{
			ObJointAndMatIndicesStruct indices;
			indices.per_ob_data_index = ob.per_ob_vert_data_index;
			indices.material_index = opengl_mat.material_data_index;
			indices.joints_base_index = ob.joint_matrices_base_index;
			this->ob_joint_and_mat_indices_uniform_buf_ob->updateData(/*dest offset=*/0, &indices, sizeof(ObJointAndMatIndicesStruct));

			// Without bindless textures, the material data doesn't contain the textures, so bind them to texture units.  (MDI requires bindless textures.)
			if(!use_bindless_textures && shader_prog->uses_phong_uniforms)
				bindTexturesForPhongProg(opengl_mat);
		}
	}
	else if(shader_prog->uses_phong_uniforms)
	{
		PhongUniforms uniforms;
		std::memset(&uniforms, 0, sizeof(PhongUniforms)); // So padding is zeroed, for the comparison in updatePhongUniformBuf()
		setUniformsForPhongProg(opengl_mat, mesh_data, uniforms);

	#if MULTIPLE_PHONG_UNIFORM_BUFS_SUPPORT
		const uint32 use_batch_index = settings.use_multiple_phong_uniform_bufs ? myMin(batch_index, 63u) : 0;

		this->phong_uniform_buf_obs[use_batch_index]->updateData(/*dest offset=*/0, &uniforms, sizeof(PhongUniforms));

		if(use_batch_index != current_bound_phong_uniform_buf_ob_index)
		{
			glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/PHONG_UBO_BINDING_POINT_INDEX, this->phong_uniform_buf_obs[use_batch_index]->handle);
			current_bound_phong_uniform_buf_ob_index = use_batch_index;
		}
	#else
		GLARE_DECLARE_USED(batch_index); // Suppress warning about unused var
		updatePhongUniformBuf(uniforms);
	#endif

		if(!use_bindless_textures)
			bindTexturesForPhongProg(opengl_mat);
	}
	else // Else outline program or shader created by user code:
	{
		assert(!shader_prog->is_depth_draw); // depth draws should be done in drawBatchWithDenormalisedData(), not in this drawBatch() function.

		if(shader_prog->time_loc >= 0)
			glUniform1f(shader_prog->time_loc, this->current_time);
		if(shader_prog->colour_loc >= 0)
			glUniform3fv(shader_prog->colour_loc, 1, &opengl_mat.albedo_linear_rgb.r);
		if(shader_prog->campos_os_loc >= 0)
		{
			Matrix4f world_to_ob;
			ob.ob_to_world_matrix.getInverseForAffine3Matrix(world_to_ob);
			const Vec4f campos_ws = this->current_scene->cam_to_world.getColumn(3);
			const Vec4f campos_os = world_to_ob * campos_ws;
			glUniform3fv(shader_prog->campos_os_loc, 1, campos_os.x);
		}
		if(shader_prog->ob_random_num_loc >= 0)
			glUniform1i(shader_prog->ob_random_num_loc, ob.random_num);

		if(shader_prog->albedo_texture_loc >= 0 && opengl_mat.albedo_texture.nonNull())
		{
			bindTextureToPhongTextureUnit(*opengl_mat.albedo_texture, DIFFUSE_TEXTURE_UNIT_INDEX);
			glUniform1i(shader_prog->albedo_texture_loc, DIFFUSE_TEXTURE_UNIT_INDEX);
		}

		// Set user uniforms
		for(size_t i=0; i<shader_prog->user_uniform_info.size(); ++i)
		{
			switch(shader_prog->user_uniform_info[i].uniform_type)
			{
			case UserUniformInfo::UniformType_Vec2:
				glUniform2fv(shader_prog->user_uniform_info[i].loc, 1, (const float*)&opengl_mat.user_uniform_vals[i].vec2);
				break;
			case UserUniformInfo::UniformType_Vec3:
				glUniform3fv(shader_prog->user_uniform_info[i].loc, 1, (const float*)&opengl_mat.user_uniform_vals[i].vec3);
				break;
			case UserUniformInfo::UniformType_Int:
				glUniform1i(shader_prog->user_uniform_info[i].loc, opengl_mat.user_uniform_vals[i].intval);
				break;
			case UserUniformInfo::UniformType_Float:
				glUniform1f(shader_prog->user_uniform_info[i].loc, opengl_mat.user_uniform_vals[i].floatval);
				break;
			case UserUniformInfo::UniformType_Sampler2D:
				assert(0); // TODO
				break;
			}
		}
	}

	GLenum draw_mode;
	if(ob.object_type == 0)
		draw_mode = GL_TRIANGLES;
	else
	{
		draw_mode = GL_LINES;
		glLineWidth(ob.line_width);
	}

	if(use_multi_draw_indirect && shader_prog->supports_gpu_resident)
	{
		int index_type_size_B = 1;
		if(mesh_data.getIndexType() == GL_UNSIGNED_BYTE)
			index_type_size_B = 1;
		else if(mesh_data.getIndexType() == GL_UNSIGNED_SHORT)
			index_type_size_B = 2;
		else
			index_type_size_B = 4;

		// A mesh might have indices 0, 1, 2.  
		/*
		indices
		----------
		mesh_0 indices                                       mesh_1 indices
		[0, 1, 2, 0, 2, 3, ....                              , 0, 1, 2, 0, 2, 3, ...                          ]


		vertex data
		-----------
		mesh 0 vertex data                                          mesh 1 vertex data
		[0.2343, 0.1243, 0.645, ...                                 , 0.865, 2.343, 0.454, ....                   ]

		So we need to add a constant to the index values for mesh_1 - this is the offset into the vertex buffer at which mesh 1 vertex data is at.
		This is the baseVertex argument.
		*/

		const size_t instance_count = ob.instance_matrix_vbo.nonNull() ? ob.num_instances_to_draw : 1;

		const size_t total_buffer_offset = mesh_data.indices_vbo_handle.offset + prim_start_offset_B;
		assert(total_buffer_offset % index_type_size_B == 0);

		assert(num_draw_commands < MAX_BUFFERED_DRAW_COMMANDS);
		DrawElementsIndirectCommand& command = this->draw_commands_buffer[num_draw_commands];
		command.count = (GLsizei)num_indices;
		command.instanceCount = (uint32)instance_count;
		command.firstIndex = (uint32)(total_buffer_offset / index_type_size_B); // First index is not a byte offset, but a number-of-indices offset.
		command.baseVertex = mesh_data.vbo_handle.base_vertex; // "Specifies a constant that should be added to each element of indices when chosing elements from the enabled vertex arrays."
		command.baseInstance = 0;

		// Push back per-ob-vert-data and material indices to mat_and_ob_indices_buffer.
		doCheck((ob.per_ob_vert_data_index >= 0) && ((size_t)ob.per_ob_vert_data_index < this->per_ob_vert_data_buffer->byteSize() / sizeof(PerObjectVertUniforms)));
		doCheck((opengl_mat.material_data_index >= 0) && ((size_t)opengl_mat.material_data_index < this->phong_buffer->byteSize() / sizeof(PhongUniforms)));
		if(ob.mesh_data->usesSkinning())
			doCheck(ob.joint_matrices_base_index >= 0 && (size_t)ob.joint_matrices_base_index < this->joint_matrices_ssbo->byteSize() / sizeof(Matrix4f));


		uint32* const ob_and_mat_indices_buffer_write_ptr = &this->ob_and_mat_indices_buffer[num_draw_commands * OB_AND_MAT_INDICES_STRIDE];
		ob_and_mat_indices_buffer_write_ptr[0] = ob.per_ob_vert_data_index;
		ob_and_mat_indices_buffer_write_ptr[1] = ob.joint_matrices_base_index;
		ob_and_mat_indices_buffer_write_ptr[2] = opengl_mat.material_data_index;

		num_draw_commands++;

		//conPrint("   appended draw call.");

		//const size_t max_contiguous_draws_remaining_a = draw_indirect_circ_buf.contiguousBytesRemaining() / sizeof(DrawElementsIndirectCommand);
		//const size_t max_contiguous_draws_remaining_b = ob_and_mat_indices_circ_buf.contiguousBytesRemaining() / (sizeof(int) * 4);
		//assert(max_contiguous_draws_remaining_a == max_contiguous_draws_remaining_b);
		//assert(max_contiguous_draws_remaining_b >= 1);

		if((num_draw_commands == MAX_BUFFERED_DRAW_COMMANDS) /*(draw_commands.size() >= max_contiguous_draws_remaining_b)*/ || (instance_count > 1))
			submitBufferedDrawCommands();
	}
	else // else if not using multi-draw-indirect for this shader:
	{
		if(ob.instance_matrix_vbo.nonNull() && ob.num_instances_to_draw > 0)
		{
			const size_t total_buffer_offset = mesh_data.indices_vbo_handle.offset + prim_start_offset_B;
			drawElementsInstancedBaseVertex(draw_mode, (GLsizei)num_indices, mesh_data.getIndexType(), (void*)total_buffer_offset, (uint32)ob.num_instances_to_draw, mesh_data.vbo_handle.base_vertex);
		}
		else
		{
			const size_t total_buffer_offset = mesh_data.indices_vbo_handle.offset + prim_start_offset_B;
			drawElementsBaseVertex(draw_mode, (GLsizei)num_indices, mesh_data.getIndexType(), (void*)total_buffer_offset, mesh_data.vbo_handle.base_vertex);
		}
	}

	this->num_indices_submitted += num_indices;
	//this->num_face_groups_submitted++;
}


// Draw a batch with a GLObjectBatchDrawInfo
void OpenGLEngine::drawBatchWithDenormalisedData(const GLObject& ob, const GLObjectBatchDrawInfo& batch, [[maybe_unused]] uint32 batch_index)
{
	const uint32 prim_start_offset = batch.prim_start_offset_B;
	const uint32 num_indices = batch.num_indices;

	if(num_indices == 0)
		return;

	const bool prog_supports_GPU_resident = BitUtils::isBitSet(batch.program_index_and_flags, PROG_SUPPORTS_GPU_RESIDENT_BITFLAG);
	assert(prog_supports_GPU_resident == this->prog_vector[batch.getProgramIndex()]->supports_gpu_resident);

	const bool use_MDI_for_batch = use_multi_draw_indirect && prog_supports_GPU_resident;

	const GLenum draw_mode = GL_TRIANGLES;

	const GLenum index_type = (GLenum)(ob.index_type_and_log2_size & 0xFFFF);
	const uint32 index_type_log2_size_B = ob.index_type_and_log2_size >> 16;
	assert(index_type == ob.mesh_data->getIndexType());
	assert((index_type_log2_size_B == indexTypeLog2SizeBytes(index_type)) && ((1u << index_type_log2_size_B) == indexTypeSizeBytes(index_type)));

	
	if(!use_MDI_for_batch)
	{
		// non-MDI path:

		if(use_ob_and_mat_data_gpu_resident && prog_supports_GPU_resident)
		{
			ObJointAndMatIndicesStruct indices;
			indices.per_ob_data_index = ob.per_ob_vert_data_index;
			indices.joints_base_index = ob.joint_matrices_base_index;

			if(use_bindless_textures)
			{
				indices.material_index = batch.material_data_or_mat_index; // With bindless textures, material_data_or_mat_index is the material data index.  See rebuildDenormalisedDrawData().
			}
			else
			{
				// Without bindless textures, material_data_or_mat_index is the index into ob.materials, and the material data doesn't contain the textures, so bind them to texture units.
				const OpenGLMaterial& opengl_mat = ob.materials[batch.material_data_or_mat_index];
				indices.material_index = opengl_mat.material_data_index;

				const OpenGLProgram* const prog = this->prog_vector[batch.getProgramIndex()].ptr();
				if(prog->uses_phong_uniforms)
					bindTexturesForPhongProg(opengl_mat);
				else if(prog->is_depth_draw && prog->depth_draw_samples_diffuse_tex)
				{
					assert(opengl_mat.albedo_texture.nonNull()); // The depth shader samples the diffuse texture, so the material must have one.
					bindTextureToPhongTextureUnit(*opengl_mat.albedo_texture, DIFFUSE_TEXTURE_UNIT_INDEX); // Batches using this prog aren't merged, so this batch has a single material.
				}
			}

			this->ob_joint_and_mat_indices_uniform_buf_ob->updateData(/*dest offset=*/0, &indices, sizeof(ObJointAndMatIndicesStruct));
		}
		else
		{
			const OpenGLProgram* const prog = this->prog_vector[batch.getProgramIndex()].ptr();

			// Set per-object vert uniforms.  Only do this if the current object has changed.
			if(&ob != current_uniforms_ob)
			{
				if(prog->per_ob_data_index_loc >= 0) // If the program reads per-object data from per_ob_vert_data_buffer, just tell it which object's data to use:
				{
					assert(ob.per_ob_vert_data_index >= 0);
					glUniform1i(prog->per_ob_data_index_loc, ob.per_ob_vert_data_index);
				}
				else if(prog->uses_vert_uniform_buf_obs)
				{
					PerObjectVertUniforms uniforms;
					uniforms.model_matrix = ob.ob_to_world_matrix;
					uniforms.normal_matrix = ob.ob_to_world_normal_matrix;
					for(int i=0; i<GLObject::MAX_NUM_LIGHT_INDICES; ++i)
						uniforms.light_indices[i] = ob.light_indices[i];
					uniforms.depth_draw_depth_bias = ob.depth_draw_depth_bias;
					uniforms.model_matrix_upper_left_det = ob.ob_to_world_matrix_determinant;
					uniforms.uv0_scale = ob.mesh_data->uv0_scale;
					uniforms.uv1_scale = ob.mesh_data->uv1_scale;
					uniforms.dequantise_scale = ob.dequantise_scale;
					uniforms.dequantise_translation = ob.dequantise_translation;
					this->per_object_vert_uniform_buf_ob->updateData(/*dest offset=*/0, &uniforms, sizeof(PerObjectVertUniforms));
				}

				if(prog->uses_skinning)
				{
					assert(ob.mesh_data->usesSkinning());
					assert(ob.joint_matrices.size() > 0);

					// The joint_matrix uniform array has 256 elems, don't upload more than that.
					const size_t num_joint_matrices_to_upload = myMin<size_t>(max_num_joint_matrices_per_ob, ob.joint_matrices.size()); 
					this->joint_matrices_buf_ob->updateData(/*dest offset=*/0, /*src data=*/ob.joint_matrices[0].e, /*src size=*/num_joint_matrices_to_upload * sizeof(Matrix4f));
				}

				current_uniforms_ob = &ob;
			}

		
			// Set material uniforms.  NOTE: Setting the uniforms manually in this way (switching on shader program) is obviously quite hacky.  Improve.
			if(prog->uses_phong_uniforms)
			{
				//assert(batch.material_data_or_mat_index == ob.getUsedBatches()[batch_index].material_index);
				const OpenGLMaterial& opengl_mat = ob.materials[batch.material_data_or_mat_index]; // This is the non-MDI case, so material_data_or_mat_index is the index into ob.materials

				PhongUniforms uniforms;
				std::memset(&uniforms, 0, sizeof(PhongUniforms)); // So padding is zeroed, for the comparison in updatePhongUniformBuf()
				setUniformsForPhongProg(opengl_mat, *ob.mesh_data, uniforms);

			#if MULTIPLE_PHONG_UNIFORM_BUFS_SUPPORT
				const uint32 use_batch_index = settings.use_multiple_phong_uniform_bufs ? myMin(batch_index, 63u) : 0;

				this->phong_uniform_buf_obs[use_batch_index]->updateData(/*dest offset=*/0, &uniforms, sizeof(PhongUniforms));

				if(use_batch_index != current_bound_phong_uniform_buf_ob_index)
				{
					glBindBufferBase(GL_UNIFORM_BUFFER, /*binding point=*/PHONG_UBO_BINDING_POINT_INDEX, this->phong_uniform_buf_obs[use_batch_index]->handle);
					current_bound_phong_uniform_buf_ob_index = use_batch_index;
				}
			#else
				updatePhongUniformBuf(uniforms);
			#endif

				if(!use_bindless_textures)
					bindTexturesForPhongProg(opengl_mat);
			}
			else if(prog->is_depth_draw)
			{
				// Slow, non-MDI path:
				assert(!use_multi_draw_indirect); // If multi-draw-indirect was enabled, depth-draw mats would be handled in (use_MDI_and_prog_supports_MDI) branch.

				if(prog->depth_draw_reads_depth_uniforms)
				{
					assert(batch.material_data_or_mat_index == ob.depth_draw_batches[batch_index].material_data_or_mat_index);
					const OpenGLMaterial& opengl_mat = ob.materials[batch.material_data_or_mat_index]; // This is the non-MDI case, so material_data_or_mat_index is the index into ob.materials

					DepthUniforms uniforms;
					uniforms.texture_upper_left_matrix_col0.x = opengl_mat.tex_matrix.e[0];
					uniforms.texture_upper_left_matrix_col0.y = opengl_mat.tex_matrix.e[2];
					uniforms.texture_upper_left_matrix_col1.x = opengl_mat.tex_matrix.e[1];
					uniforms.texture_upper_left_matrix_col1.y = opengl_mat.tex_matrix.e[3];
					uniforms.texture_matrix_translation = opengl_mat.tex_translation;

					if(prog->depth_draw_samples_diffuse_tex)
					{
						assert(opengl_mat.albedo_texture.nonNull()); // The depth shader samples the diffuse texture, so the material must have one.
						if(this->use_bindless_textures)
						{
							uniforms.diffuse_tex = opengl_mat.albedo_texture->getBindlessTextureHandle();
						}
						else
						{
							assert(prog->uniform_locations.diffuse_tex_location >= 0);
							bindTextureToPhongTextureUnit(*opengl_mat.albedo_texture, DIFFUSE_TEXTURE_UNIT_INDEX);
						}
					}
					else
						uniforms.diffuse_tex = 0;


					// Just set IMPOSTER_TEX_HAS_MULTIPLE_ANGLES flag which is the only one used in depth_frag_shader.glsl
					uniforms.flags                   = opengl_mat.imposter_tex_has_multiple_angles ? IMPOSTER_TEX_HAS_MULTIPLE_ANGLES : 0;
					uniforms.begin_fade_out_distance = opengl_mat.begin_fade_out_distance;
					uniforms.end_fade_out_distance   = opengl_mat.end_fade_out_distance;
					uniforms.materialise_lower_z	 = opengl_mat.materialise_lower_z;
					uniforms.materialise_upper_z	 = opengl_mat.materialise_upper_z;
					uniforms.materialise_start_time  = opengl_mat.materialise_start_time;

					this->depth_uniform_buf_ob->updateData(/*dest offset=*/0, &uniforms, sizeof(DepthUniforms));
				}
			}
			else // Else outline program or shader created by user code:
			{
				assert(prog != this->env_prog.getPointer()); // env_prog drawing is done in drawBatch()

				// Slow path:
				assert(batch.material_data_or_mat_index == ob.getUsedBatches()[batch_index].material_index);
				const OpenGLMaterial& opengl_mat = ob.materials[batch.material_data_or_mat_index];

				if(prog->time_loc >= 0)
					glUniform1f(prog->time_loc, this->current_time);
				if(prog->colour_loc >= 0)
					glUniform3fv(prog->colour_loc, 1, &opengl_mat.albedo_linear_rgb.r);
				if(prog->campos_os_loc >= 0)
				{
					Matrix4f world_to_ob;
					ob.ob_to_world_matrix.getInverseForAffine3Matrix(world_to_ob);
					const Vec4f campos_ws = this->current_scene->cam_to_world.getColumn(3);
					const Vec4f campos_os = world_to_ob * campos_ws;
					glUniform3fv(prog->campos_os_loc, 1, campos_os.x);
				}
				if(prog->ob_random_num_loc >= 0)
					glUniform1ui(prog->ob_random_num_loc, ob.random_num);

				if(prog->albedo_texture_loc >= 0 && opengl_mat.albedo_texture)
				{
					bindTextureToPhongTextureUnit(*opengl_mat.albedo_texture, DIFFUSE_TEXTURE_UNIT_INDEX);
					glUniform1i(prog->albedo_texture_loc, DIFFUSE_TEXTURE_UNIT_INDEX);
				}

				assert(getBoundTexture2D(FBM_TEXTURE_UNIT_INDEX)        == fbm_tex->texture_handle);

				// Set user uniforms
				for(size_t i=0; i<prog->user_uniform_info.size(); ++i)
				{
					switch(prog->user_uniform_info[i].uniform_type)
					{
					case UserUniformInfo::UniformType_Vec2:
						glUniform2fv(prog->user_uniform_info[i].loc, 1, (const float*)&opengl_mat.user_uniform_vals[i].vec2);
						break;
					case UserUniformInfo::UniformType_Vec3:
						glUniform3fv(prog->user_uniform_info[i].loc, 1, (const float*)&opengl_mat.user_uniform_vals[i].vec3);
						break;
					case UserUniformInfo::UniformType_Int:
						glUniform1i(prog->user_uniform_info[i].loc, opengl_mat.user_uniform_vals[i].intval);
						break;
					case UserUniformInfo::UniformType_Float:
						glUniform1f(prog->user_uniform_info[i].loc, opengl_mat.user_uniform_vals[i].floatval);
						break;
					case UserUniformInfo::UniformType_Sampler2D:
						assert(0); // TODO
						break;
					}
				}
			}
		}

		assert(ob.indices_vbo_handle_offset == ob.mesh_data->indices_vbo_handle.offset);
		assert(ob.vbo_handle_base_vertex == (uint32)ob.mesh_data->vbo_handle.base_vertex);

		if(ob.instance_matrix_vbo.nonNull() && ob.num_instances_to_draw > 0)
		{
			const size_t total_buffer_offset = ob.indices_vbo_handle_offset + prim_start_offset;
			drawElementsInstancedBaseVertex(draw_mode, (GLsizei)num_indices, index_type, (void*)total_buffer_offset, (uint32)ob.num_instances_to_draw, ob.vbo_handle_base_vertex);
		}
		else
		{
			const size_t total_buffer_offset = ob.indices_vbo_handle_offset + prim_start_offset;
			drawElementsBaseVertex(draw_mode, (GLsizei)num_indices, index_type, (void*)total_buffer_offset, ob.vbo_handle_base_vertex);
		}
	}
	else // else if use_MDI_for_batch:
	{
		// A mesh might have indices 0, 1, 2.  
		/*
		indices
		----------
		mesh_0 indices                                       mesh_1 indices
		[0, 1, 2, 0, 2, 3, ....                              , 0, 1, 2, 0, 2, 3, ...                          ]
		
		
		vertex data
		-----------
		mesh 0 vertex data                                          mesh 1 vertex data
		[0.2343, 0.1243, 0.645, ...                                 , 0.865, 2.343, 0.454, ....                   ]

		So we need to add a constant to the index values for mesh_1 - this is the offset into the vertex buffer at which mesh 1 vertex data is at.
		This is the baseVertex argument.
		*/

		const uint32 instance_count = (ob.instance_matrix_vbo_name != 0) ? (uint32)ob.num_instances_to_draw : (uint32)1;

		assert(ob.indices_vbo_handle_offset == ob.mesh_data->indices_vbo_handle.offset);
		const uint32 total_buffer_offset = ob.indices_vbo_handle_offset + prim_start_offset;
		assert(total_buffer_offset % (1 << index_type_log2_size_B) == 0);

		assert(ob.vbo_handle_base_vertex == (uint32)ob.mesh_data->vbo_handle.base_vertex);

		assert(num_draw_commands < MAX_BUFFERED_DRAW_COMMANDS);
		DrawElementsIndirectCommand& command = this->draw_commands_buffer[num_draw_commands];
		command.count = num_indices;
		command.instanceCount = instance_count;
		command.firstIndex = total_buffer_offset >> index_type_log2_size_B; // = total_buffer_offset / index_type_size_B.  First index is not a byte offset, but a number-of-indices offset.
		command.baseVertex = ob.vbo_handle_base_vertex; // "Specifies a constant that should be added to each element of indices when choosing elements from the enabled vertex arrays."
		command.baseInstance = 0;


		// Push back per-ob-vert-data and material indices to mat_and_ob_indices_buffer.
		doCheck((ob.per_ob_vert_data_index >= 0) && ((size_t)ob.per_ob_vert_data_index < this->per_ob_vert_data_buffer->byteSize() / sizeof(PerObjectVertUniforms)));
		doCheck((batch.material_data_or_mat_index >= 0) && ((size_t)batch.material_data_or_mat_index < this->phong_buffer->byteSize() / sizeof(PhongUniforms)));
#ifndef NDEBUG
		//const OpenGLMaterial& opengl_mat = ob.materials[is_depth_draw ? ob.depth_draw_batch_material_indices[batch_index] : ob.mesh_data->batches[batch_index].material_index];
		//assert(batch.material_data_index == opengl_mat.material_data_index);

		if(ob.mesh_data->usesSkinning())
			doCheck(ob.joint_matrices_base_index >= 0 && (size_t)ob.joint_matrices_base_index < this->joint_matrices_ssbo->byteSize() / sizeof(Matrix4f));
#endif

		uint32* const ob_and_mat_indices_buffer_write_ptr = &this->ob_and_mat_indices_buffer[num_draw_commands * OB_AND_MAT_INDICES_STRIDE];
		ob_and_mat_indices_buffer_write_ptr[0] = ob.per_ob_vert_data_index;
		ob_and_mat_indices_buffer_write_ptr[1] = ob.joint_matrices_base_index;
		ob_and_mat_indices_buffer_write_ptr[2] = batch.material_data_or_mat_index;

		num_draw_commands++;

		//conPrint("   appended draw call.");

		//const size_t max_contiguous_draws_remaining_a = draw_indirect_circ_buf.contiguousBytesRemaining() / sizeof(DrawElementsIndirectCommand);
		//const size_t max_contiguous_draws_remaining_b = ob_and_mat_indices_circ_buf.contiguousBytesRemaining() / (sizeof(int) * 4);
		//assert(max_contiguous_draws_remaining_a == max_contiguous_draws_remaining_b);
		//assert(max_contiguous_draws_remaining_b >= 1);

		if((num_draw_commands == MAX_BUFFERED_DRAW_COMMANDS) /*(draw_commands.size() >= max_contiguous_draws_remaining_b)*/ || (instance_count > 1))
			submitBufferedDrawCommands();
	}

	this->num_indices_submitted += num_indices;
	//this->num_face_groups_submitted++;
}


void OpenGLEngine::submitBufferedDrawCommands()
{
	assert(use_multi_draw_indirect);

	//conPrint("Flushing " + toString(this->draw_commands.size()) + " draw commands");

	if(num_draw_commands > 0)
	{
		//const size_t max_contiguous_draws = draw_indirect_circ_buf.contiguousBytesRemaining() / sizeof(DrawElementsIndirectCommand);
		/*{
			const size_t max_contiguous_draws_remaining_a = draw_indirect_circ_buf.contiguousBytesRemaining()      / sizeof(DrawElementsIndirectCommand);
			const size_t max_contiguous_draws_remaining_b = ob_and_mat_indices_circ_buf.contiguousBytesRemaining() / (sizeof(int) * 4);
			assert(max_contiguous_draws_remaining_a == max_contiguous_draws_remaining_b);
			assert(max_contiguous_draws_remaining_b >= 1);
		}*/

#if USE_CIRCULAR_BUFFERS_FOR_MDI
		void* ob_and_mat_ind_write_ptr = ob_and_mat_indices_circ_buf.getRangeForCPUWriting(ob_and_mat_indices_buffer.dataSizeBytes());
		std::memcpy(ob_and_mat_ind_write_ptr, ob_and_mat_indices_buffer.data(), ob_and_mat_indices_buffer.dataSizeBytes());

		void* draw_cmd_write_ptr = draw_indirect_circ_buf.getRangeForCPUWriting(draw_commands.dataSizeBytes());
		std::memcpy(draw_cmd_write_ptr, draw_commands.data(), draw_commands.dataSizeBytes());

		draw_indirect_buffer->bind();

		const size_t ob_and_mat_offset = (uint8*)ob_and_mat_ind_write_ptr - (uint8*)ob_and_mat_indices_circ_buf.buffer;
		glBindBufferRange(GL_SHADER_STORAGE_BUFFER, /*index=*/OB_AND_MAT_INDICES_SSBO_BINDING_POINT_INDEX, ob_and_mat_indices_ssbo->handle, /*offset=*/ob_and_mat_offset, ob_and_mat_indices_buffer.dataSizeBytes());

		glMemoryBarrier(GL_CLIENT_MAPPED_BUFFER_BARRIER_BIT);
#else

		// Upload mat_and_ob_indices_buffer to GPU
		
		// Invalidate ob_and_mat_indices SSBO, as we will probably just be updating and using part of the buffer below.
		// This hopefully allows the driver some leeway in discarding the rest of the buffer, thereby increasing efficiency.
		// NOTE: On AMD, overwriting this buffer at offset 0 for each flush gives garbage geometry: draws from earlier flushes that are still executing read the
		// indices written for the current flush, even without the invalidate.  This is a driver bug, as glBufferSubData should be ordered after previous draws.
		// glFinish() after each multi-draw call, or orphaning the buffer (glBufferData with NULL) before writing it, fixes it.  (draw_indirect_buffer isn't affected.)
		// A robust fix would be to write each flush's indices at increasing offsets, bind the written range with glBindBufferRange, and orphan only when wrapping.
		ob_and_mat_indices_ssbo->invalidateBufferData(); // Binds and then invalidates

		assert(num_draw_commands * (sizeof(uint32) * OB_AND_MAT_INDICES_STRIDE) <= ob_and_mat_indices_ssbo->byteSize());
		ob_and_mat_indices_ssbo->updateData(/*dest offset=*/0, ob_and_mat_indices_buffer.data(), num_draw_commands * (sizeof(uint32) * OB_AND_MAT_INDICES_STRIDE), /*bind needed=*/false);


#if USE_DRAW_INDIRECT_BUFFER_FOR_MDI
		draw_indirect_buffer->invalidateBufferData();
		assert(num_draw_commands * sizeof(DrawElementsIndirectCommand) <= draw_indirect_buffer->byteSize());
		draw_indirect_buffer->updateData(/*offset=*/0, this->draw_commands_buffer.data(), num_draw_commands * sizeof(DrawElementsIndirectCommand));
#endif

#endif
		
#if !defined(OSX) && !defined(EMSCRIPTEN)
		glMultiDrawElementsIndirect(
			GL_TRIANGLES,
			this->current_index_type, // index type
#if USE_DRAW_INDIRECT_BUFFER_FOR_MDI
			0, // indirect - bytes into the GL_DRAW_INDIRECT_BUFFER.
#elif USE_CIRCULAR_BUFFERS_FOR_MDI
			(void*)((uint8*)draw_cmd_write_ptr - (uint8*)draw_indirect_circ_buf.buffer), // indirect - bytes into the GL_DRAW_INDIRECT_BUFFER.
#else
			this->draw_commands.data(), // Read draw command structures from CPU memory
#endif
			(GLsizei)num_draw_commands, // drawcount
			0 // stride - use 0 to mean tightly packed.
		);
#endif // end ifndef OSX

#if USE_CIRCULAR_BUFFERS_FOR_MDI
		ob_and_mat_indices_circ_buf.finishedCPUWriting(ob_and_mat_ind_write_ptr, ob_and_mat_indices_buffer.dataSizeBytes());
		draw_indirect_circ_buf.finishedCPUWriting(draw_cmd_write_ptr, draw_commands.dataSizeBytes());
#endif

		this->num_multi_draw_indirect_calls++;

		// Now that we have submitted the multi-draw call, start writing to the front of ob_and_mat_indices_buffer and draw_commands again.
		num_draw_commands = 0;
	}
}


Reference<OpenGLTexture> OpenGLEngine::loadCubeMap(const std::vector<Reference<Map2D> >& face_maps, const TextureParams& params)
{
	if(dynamic_cast<const ImageMapFloat*>(face_maps[0].getPointer()))
	{
		std::vector<const void*> tex_data(6);
		for(int i=0; i<6; ++i)
		{
			const ImageMapFloat* imagemap = static_cast<const ImageMapFloat*>(face_maps[i].getPointer());

			if(imagemap->getN() != 3)
				throw glare::Exception("Texture has unhandled number of components: " + toString(imagemap->getN()));

			tex_data[i] = imagemap->getData();
		}

		const size_t tex_xres = face_maps[0]->getMapWidth();
		const size_t tex_yres = face_maps[0]->getMapHeight();
		Reference<OpenGLTexture> opengl_tex = new OpenGLTexture();
		opengl_tex->createCubeMap(tex_xres, tex_yres, this, tex_data, OpenGLTextureFormat::Format_RGB_Linear_Float, params.filtering);

		//this->opengl_textures.insert(std::make_pair(key, opengl_tex)); // Store

		return opengl_tex;
	}
	/*else if(dynamic_cast<const ImageMap<half, HalfComponentValueTraits>*>(&map2d))
	{
		const ImageMap<half, HalfComponentValueTraits>* imagemap = static_cast<const ImageMap<half, HalfComponentValueTraits>*>(&map2d);

		// Compute hash of map
		const uint64 key = XXH64(imagemap->getData(), imagemap->getDataSize() * sizeof(half), 1);

		auto res = this->opengl_textures.find(key);
		if(res == this->opengl_textures.end())
		{
			// Load texture
			unsigned int tex_xres = map2d.getMapWidth();
			unsigned int tex_yres = map2d.getMapHeight();

			if(imagemap->getN() == 3)
			{
				Reference<OpenGLTexture> opengl_tex = new OpenGLTexture();
				opengl_tex->load(tex_xres, tex_yres, (uint8*)imagemap->getData(), this, target, GL_RGB, GL_RGB, GL_HALF_FLOAT,
					OpenGLTexture::Filtering_Fancy
				);

				this->opengl_textures.insert(std::make_pair(key, opengl_tex)); // Store

				return opengl_tex;
			}
			else
				throw glare::Exception("Texture has unhandled number of components: " + toString(imagemap->getN()));

		}
		else // Else if this map has already been loaded into an OpenGL Texture:
		{
			return res->second;
		}
	}*/
	else
	{
		throw glare::Exception("Unhandled texture type.");
	}
}


// If the texture identified by key has been loaded into OpenGL, then return the OpenGL texture.
// Otherwise load the texture from map2d into OpenGL immediately.
Reference<OpenGLTexture> OpenGLEngine::getOrLoadOpenGLTextureForMap2D(const OpenGLTextureKey& key, const Map2D& map2d, const TextureParams& params)
{
	ZoneScoped; // Tracy profiler

	auto res = this->opengl_textures.find(key);
	if(res != this->opengl_textures.end())// if this map has already been loaded into an OpenGL Texture:
	{
		if(res->second.value->getRefCount() == 1)
			this->textureBecameUsed(res->second.value.ptr());
		return res->second.value;
	}

	if(params.allow_compression)
	{
		assert(params.use_mipmaps);
	}

	if(params.filtering != OpenGLTexture::Filtering_Fancy)
	{
		assert(params.use_mipmaps == false);
	}

	// Build or get texture data
	Reference<TextureData> texture_data;
	if(const CompressedImage* compressed_img = dynamic_cast<const CompressedImage*>(&map2d))
	{
		texture_data = compressed_img->texture_data; // If the image map just holds already compressed data, use it.
	}
	else
	{
		const bool use_compression = params.allow_compression && this->DXTTextureCompressionSupportedAndEnabled() && params.use_mipmaps && OpenGLTexture::areTextureDimensionsValidForCompression(map2d); // The non mip-mapping code-path doesn't allow compression
		texture_data = TextureProcessing::buildTextureData(&map2d, this->mem_allocator.ptr(), this->main_task_manager, use_compression, params.use_mipmaps, params.convert_float_to_half);
	}

	OpenGLTextureLoadingProgress loading_progress;
	TextureLoading::initialiseTextureLoadingProgress(this, key, params, texture_data, loading_progress);

	const int MAX_ITERS = 1000;
	int i = 0;
	for(; i<MAX_ITERS; ++i)
	{
		testAssert(loading_progress.loadingInProgress());
		const size_t MAX_UPLOAD_SIZE_B = 1000000000ull;
		size_t total_bytes_uploaded = 0;
		TextureLoading::partialLoadTextureIntoOpenGL(loading_progress, total_bytes_uploaded, MAX_UPLOAD_SIZE_B);
		if(loading_progress.done())
			break;
	}
	runtimeCheck(i < MAX_ITERS);

	addOpenGLTexture(loading_progress.opengl_tex->key, loading_progress.opengl_tex);
	return loading_progress.opengl_tex;
}


void OpenGLEngine::addOpenGLTexture(const OpenGLTextureKey& key, const Reference<OpenGLTexture>& opengl_tex)
{
	ZoneScoped; // Tracy profiler

	opengl_tex->key = key;
	opengl_tex->m_opengl_engine = this;
	opengl_tex->inserted_into_opengl_textures = true;
	this->opengl_textures.set(key, opengl_tex);

	if(opengl_tex->texture_data.nonNull())
		this->tex_CPU_mem_usage += opengl_tex->texture_data->totalCPUMemUsage();

	this->tex_GPU_mem_usage += opengl_tex->getTotalStorageSizeB();

	textureBecameUsed(opengl_tex.ptr());

	trimTextureUsage();
}


void OpenGLEngine::removeOpenGLTexture(const OpenGLTextureKey& key)
{
	auto it = this->opengl_textures.find(key);

	if(it != this->opengl_textures.end())
	{
		OpenGLTexture* tex = it->second.value.ptr();

		if(tex->texture_data.nonNull())
		{
			assert(this->tex_CPU_mem_usage >= tex->texture_data->totalCPUMemUsage());
			this->tex_CPU_mem_usage -= tex->texture_data->totalCPUMemUsage();
		}

		tex->inserted_into_opengl_textures = false;

		assert(this->tex_GPU_mem_usage >= tex->getTotalStorageSizeB());
		this->tex_GPU_mem_usage -= tex->getTotalStorageSizeB();

		this->opengl_textures.erase(it);
	}
}


bool OpenGLEngine::isOpenGLTextureInsertedForKey(const OpenGLTextureKey& key) const
{
	return this->opengl_textures.isInserted(key);
}


float OpenGLEngine::getPixelDepth(int pixel_x, int pixel_y)
{
	// TODO: update with new infinite perspective projection matrix code.

	float depth;
	glReadPixels(pixel_x, pixel_y, 
		1, 1,  // width, height
		GL_DEPTH_COMPONENT, GL_FLOAT, 
		&depth);

	const double z_far  = current_scene->max_draw_dist;
	const double z_near = current_scene->near_draw_dist;

	// From http://learnopengl.com/#!Advanced-OpenGL/Depth-testing
	float z = depth * 2.0f - 1.0f; 
	float linear_depth = (float)((2.0 * z_near * z_far) / (z_far + z_near - z * (z_far - z_near)));
	return linear_depth;
}


Reference<ImageMap<uint8, UInt8ComponentValueTraits> > OpenGLEngine::getRenderedColourBuffer(size_t xres, size_t yres, bool buffer_has_alpha)
{
	const bool capture_alpha = buffer_has_alpha;

	// Get current byte alignment for the start of each row in memory, this is needed for reading as GL_RGB since the row size may not be a multiple of 4 bytes (which GL_PACK_ALIGNMENT probably is).
	GLint alignment;
	glGetIntegerv(GL_PACK_ALIGNMENT, &alignment);

	const int N = capture_alpha ? 4 : 3;
	ImageMapUInt8Ref map = new ImageMapUInt8(xres, yres, N);

	runtimeCheck((alignment > 0) && Maths::isPowerOfTwo(alignment));
	const size_t row_B = Maths::roundUpToMultipleOfPowerOf2(xres * N, (size_t)alignment);
	js::Vector<uint8, 16> data(yres * row_B);

	glReadPixels(0, 0, // x, y
		(GLsizei)xres, (GLsizei)yres,  // width, height
		capture_alpha ? GL_RGBA : GL_RGB,
		GL_UNSIGNED_BYTE,
		data.data()
	);
	
	// Copy from data to map, while flipping image upside down.
	for(int dy=0; dy<yres; ++dy)
	{
		const int sy = (int)yres - dy - 1;
		std::memcpy(/*dest=*/map->getPixel(0, dy), /*src=*/&data[sy * row_B], /*size=*/xres * N);
	}

	return map;
}


// Creates some off-screen render buffers, sets as target_frame_buffer, draws the current scene.
// Then captures the draw result using glReadPixels() in getRenderedColourBuffer() and returns as an ImageMapUInt8.
Reference<ImageMap<uint8, UInt8ComponentValueTraits>> OpenGLEngine::drawToBufferAndReturnImageMap()
{
	// Save target_frame_buffer
	Reference<FrameBuffer> old_target_frame_buffer = this->target_frame_buffer;

	// Use an 8-bit format, as float formats don't seem to work with glReadPixels in WebGL.
	// And we are reading to an 8-bit image format so it makes sense.
	const OpenGLTextureFormat col_buffer_format = OpenGLTextureFormat::Format_RGBA_Linear_Uint8;

	const OpenGLTextureFormat depth_format = OpenGLTextureFormat::Format_Depth_Float;

	const int xres = myMax(16, current_scene->viewport_w);
	const int yres = myMax(16, current_scene->viewport_h);
	// MSAA on these renderbuffers is only useful if draw() renders the scene directly into target_frame_buffer.  If we are rendering to offscreen renderbuffers,
	// the scene is drawn and MSAA-resolved into main_render_framebuffer, so all that is rasterised into these buffers is the final imaging fullscreen quad and
	// the UI overlay objects.  We accept a little aliasing on the UI in exchange for a smaller buffer and one less resolve.
	const int msaa_samples = (settings.render_to_offscreen_renderbuffers || (settings.msaa_samples <= 1)) ? -1 : settings.msaa_samples;

	// Allocate renderbuffers.  Note that these must have the same format as the textures, otherwise the glBlitFramebuffer copies will fail in WebGL.
	RenderBufferRef colour_renderbuffer = new RenderBuffer(xres, yres, msaa_samples, col_buffer_format);
	RenderBufferRef depth_renderbuffer  = new RenderBuffer(xres, yres, msaa_samples, depth_format);

	FrameBufferRef render_framebuffer = new FrameBuffer();
	render_framebuffer->attachRenderBuffers(*colour_renderbuffer, GL_COLOR_ATTACHMENT0,
	                                        *depth_renderbuffer,  GL_DEPTH_ATTACHMENT);
	assert(render_framebuffer->isComplete());

	// Create render_copy_framebuffer.  This is similar to render_framebuffer except it doesn't use MSAA (is not clear to me how glReadPixels works with MSAA)
	// So we will blit from render_framebuffer to colour_copy_texture to resolve the MSAA.
	OpenGLTextureRef colour_copy_texture = new OpenGLTexture(xres, yres, this,
		ArrayRef<uint8>(), // data
		col_buffer_format,
		OpenGLTexture::Filtering_Nearest,
		OpenGLTexture::Wrapping_Clamp,
		false, // has_mipmaps
		/*MSAA_samples=*/1
	);

	OpenGLTextureRef depth_copy_texture = new OpenGLTexture(xres, yres, this,
		ArrayRef<uint8>(), // data
		depth_format,
		OpenGLTexture::Filtering_Nearest,
		OpenGLTexture::Wrapping_Clamp,
		false, // has_mipmaps
		/*MSAA_samples=*/1
	);

	FrameBufferRef render_copy_framebuffer = new FrameBuffer();
	render_copy_framebuffer->attachTextures(*colour_copy_texture, GL_COLOR_ATTACHMENT0,
	                                        *depth_copy_texture,  GL_DEPTH_ATTACHMENT);
	assert(render_copy_framebuffer->isComplete());



	this->target_frame_buffer = render_framebuffer;

	this->draw(); // Render the scene

	blitFrameBuffer(/*src_framebuffer=*/*render_framebuffer, /*dest_framebuffer=*/*render_copy_framebuffer, 
				/*num_buffers_to_copy=*/1, /*copy_buf0_colour=*/true, /*copy_buf0_depth=*/false);

	// Capture render_copy_framebuffer as an ImageMapUInt8
	render_copy_framebuffer->bindForReading();
	glReadBuffer(GL_COLOR_ATTACHMENT0);
	ImageMapUInt8Ref image = getRenderedColourBuffer(xres, yres, /*buffer has alpha=*/numChannels(col_buffer_format) == 4); // Capture the framebuffer

	FrameBuffer::unbind(); // Unbind render_copy_framebuffer for drawing, unbind render_copy_framebuffer for reading.

	// Free the framebuffers we just made
	render_framebuffer = nullptr;
	render_copy_framebuffer = nullptr;
	this->target_frame_buffer = nullptr; 
	
	// Restore target_frame_buffer
	this->target_frame_buffer = old_target_frame_buffer;

	return image;
}


void OpenGLEngine::requestFrameGrab(AsyncFrameGrabber* grabber, int dest_w, int dest_h, double frame_time)
{
	frame_grabber = grabber;
	frame_grab_dest_w = dest_w;
	frame_grab_dest_h = dest_h;
	frame_grab_time = frame_time;
}


void OpenGLEngine::setTargetFrameBufferAndViewport(const Reference<FrameBuffer> frame_buffer)
{ 
	target_frame_buffer = frame_buffer;
	setViewportDims((int)frame_buffer->xRes(), (int)frame_buffer->yRes());
}


void OpenGLEngine::setReadFrameBufferToDefault()
{
	glBindFramebuffer(GL_READ_FRAMEBUFFER, 0); // Restore read framebuffer back to default framebuffer
}


// Copies material and per-object vert data (matrices) on the GPU back to CPU mem, checks that it is the same as the current CPU state.
// For debugging.
void OpenGLEngine::checkMDIGPUDataCorrect()
{
	for(auto z = scenes.begin(); z != scenes.end(); ++z)
	{
		const OpenGLScene* scene = z->ptr();
		for(auto it = scene->objects.begin(); it != scene->objects.end(); ++it)
		{
			const GLObject* ob = it->ptr();
			for(size_t i=0; i<ob->materials.size(); ++i)
			{
				if(ob->per_ob_vert_data_index >= 0)
				{
					// Read data back from GPU
					PerObjectVertUniforms uniforms;
					per_ob_vert_data_buffer->readData(ob->per_ob_vert_data_index * sizeof(PerObjectVertUniforms), &uniforms, sizeof(PerObjectVertUniforms));

					doCheck(uniforms.model_matrix  == ob->ob_to_world_matrix);
					doCheck(uniforms.normal_matrix == ob->ob_to_world_normal_matrix);
				}


				if(ob->materials[i].material_data_index >= 0)
				{
					// Read back to CPU
					PhongUniforms phong_uniforms;
					phong_buffer->readData(ob->materials[i].material_data_index * sizeof(PhongUniforms), &phong_uniforms, sizeof(PhongUniforms));

					PhongUniforms ref_phong_uniforms;
					setUniformsForPhongProg(ob->materials[i], *ob->mesh_data, ref_phong_uniforms);

					doCheck(phong_uniforms.diffuse_tex				== ref_phong_uniforms.diffuse_tex);
					doCheck(phong_uniforms.metallic_roughness_tex	== ref_phong_uniforms.metallic_roughness_tex);
					doCheck(phong_uniforms.lightmap_tex				== ref_phong_uniforms.lightmap_tex);
					doCheck(phong_uniforms.emission_tex				== ref_phong_uniforms.emission_tex);
				}
			}
		}
	}
}


void OpenGLEngine::textureBecameUnused(OpenGLTexture* tex)
{
	assert(tex->inserted_into_opengl_textures && tex->m_opengl_engine == this);

	// opengl_textures is not designed to be used by multiple threads (not mutex protected), also making a bindless texture non-resident needs to be done on the main OpenGL context.
	// So if this method is called from off the main thread, add to a queue to process later on the main thread.
	if(PlatformUtils::getCurrentThreadID() == this->initial_thread_id)
	{
		opengl_textures.itemBecameUnused(tex->key);

#if !defined(OSX) && !defined(EMSCRIPTEN)
		// Since this texture is not being used, we can make it non-resident.
		tex->makeNonResidentIfResident();
#endif

		// conPrint("Texture " + tex->key.path + " became unused.");
		// conPrint("textures: " + toString(opengl_textures.numUsedItems()) + " used, " + toString(opengl_textures.numUnusedItems()) + " unused");
	}
	else
	{
		Lock lock(became_unused_tex_keys_mutex);
		became_unused_tex_keys.push_back(tex->key);
	}
}


void OpenGLEngine::textureBecameUsed(const OpenGLTexture* tex)
{
	assert(tex->key != "");
	assert(tex->inserted_into_opengl_textures && tex->m_opengl_engine == this);
	runtimeCheck(PlatformUtils::getCurrentThreadID() == this->initial_thread_id);

	opengl_textures.itemBecameUsed(tex->key);

	// conPrint("Texture " + tex->key.path + " became used.");
	// conPrint("textures: " + toString(opengl_textures.numUsedItems()) + " used, " + toString(opengl_textures.numUnusedItems()) + " unused");
}


static glare::AtomicInt total_gpu_mem_allocated;


void OpenGLEngine::GPUMemAllocated(size_t size)
{
	total_gpu_mem_allocated += size;

	// conPrint("Allocated " + uInt64ToStringCommaSeparated(size) + " B of GPU mem.    Total allocated: " + uInt64ToStringCommaSeparated(total_gpu_mem_allocated));
}


void OpenGLEngine::GPUMemFreed(size_t size)
{
	assert(total_gpu_mem_allocated >= (int64)size);
	total_gpu_mem_allocated -= size;

	// conPrint("Freed " + uInt64ToStringCommaSeparated(size) + " B of GPU mem.    Total allocated: " + uInt64ToStringCommaSeparated(total_gpu_mem_allocated));
}


// glGenTextures() can be really slow, like 6ms, apparently due to doing some kind of flush or synchronisation.  So allocate a bunch of names up-front and just use one from that list.
GLuint OpenGLEngine::allocTextureName()
{
	Lock lock(texture_names_mutex);

	if(texture_names.empty())
	{
		//Timer timer;
		texture_names.resize(2048);
		glGenTextures(2048, texture_names.data());
		//conPrint("\n\n\n*********************** glGenTextures took " + timer.elapsedStringMSWIthNSigFigs());
	}

	GLuint name = texture_names.back();
	texture_names.pop_back();
	return name;
}


size_t OpenGLEngine::getTotalGPUMemAllocated()
{
	return (size_t)total_gpu_mem_allocated;
}


// Process became_unused_tex_keys, the list of texture keys for textures that became unused on another thread.
void OpenGLEngine::processBecameUnusedTexKeys()
{
	Lock lock(became_unused_tex_keys_mutex);
	for(size_t i=0; i<became_unused_tex_keys.size(); ++i)
	{
		auto res = opengl_textures.find(became_unused_tex_keys[i]);
		if(res != opengl_textures.end())
		{
			// If the only reference to the texture is from opengl_textures:  Note that we need to check here since another reference may have been added since the texture was added to became_unused_tex_keys.
			if(res->second.value->getRefCount() == 1)
			{
				opengl_textures.itemBecameUnused(became_unused_tex_keys[i], res->second); // Add to unused list.

#if !defined(OSX) && !defined(EMSCRIPTEN)
				// Since this texture is not being used, we can make it non-resident.
				res->second.value->makeNonResidentIfResident();
#endif
			}
		}
	}
	became_unused_tex_keys.clear();
}


bool OpenGLEngine::removeLRUUnusedTexture()
{
	OpenGLTextureKey removed_key;
	OpenGLTextureRef removed_tex;
	if(!opengl_textures.removeLRUUnusedItem(removed_key, removed_tex))
		return false;

	if(removed_tex->texture_data.nonNull())
	{
		assert(this->tex_CPU_mem_usage >= removed_tex->texture_data->totalCPUMemUsage());
		this->tex_CPU_mem_usage -= removed_tex->texture_data->totalCPUMemUsage();
	}

	assert(this->tex_GPU_mem_usage >= removed_tex->getTotalStorageSizeB());
	this->tex_GPU_mem_usage -= removed_tex->getTotalStorageSizeB();

	removed_tex->inserted_into_opengl_textures = false;
	return true;
}


void OpenGLEngine::trimTextureUsage()
{
	ZoneScoped; // Tracy profiler

	// Remove textures from unused texture list until we are using <= max_tex_mem_usage
	while(((tex_CPU_mem_usage > max_tex_CPU_mem_usage) || (tex_GPU_mem_usage > max_tex_GPU_mem_usage)) && (opengl_textures.numUnusedItems() > 0))
	{
		const bool removed = removeLRUUnusedTexture();
		assert(removed);
		if(!removed)
			break;
	}
}


void OpenGLEngine::clearTextureCache()
{
	// Textures may have become unused on another thread since the last draw() call, in which case they are still in opengl_textures but are
	// not in the unused list yet.  Fold them into the unused list first so that they get removed as well.
	processBecameUnusedTexKeys();

	while(removeLRUUnusedTexture())
	{}
}


void OpenGLEngine::addScene(const Reference<OpenGLScene>& scene)
{
	scenes.insert(scene);
}


void OpenGLEngine::removeScene(const Reference<OpenGLScene>& scene)
{
	// Free the env object's per-object data spot, allocated in setEnvMat().
	if(scene->env_ob.nonNull() && (scene->env_ob->per_ob_vert_data_index >= 0))
	{
		this->per_ob_vert_data_free_indices.insert(scene->env_ob->per_ob_vert_data_index);
		scene->env_ob->per_ob_vert_data_index = -1;
	}

	scenes.erase(scene);
}


void OpenGLEngine::setCurrentScene(const Reference<OpenGLScene>& scene)
{
	current_scene = scene;
}


void OpenGLEngine::setMSAASamples(int samples)
{
	settings.msaa_samples = samples;

#if !defined(EMSCRIPTEN) // WebGL doesn't have multisample toggling.
	if(settings.msaa_samples <= 1)
		glDisable(GL_MULTISAMPLE); // The initial value for GL_MULTISAMPLE is GL_TRUE.
	else
		glEnable(GL_MULTISAMPLE);
#endif
}


void OpenGLEngine::setSSAOEnabled(bool ssao_enabled)
{
	settings.ssao = ssao_enabled;

	if(settings.ssao && !compute_ssao_prog)
	{
		compute_ssao_prog = buildComputeSSAOProg();
		blur_ssao_prog = buildBlurSSAOProg();
		ssr_blur_pyramid->build(*this, MATERIAL_COMMON_UBO_BINDING_POINT_INDEX);
		prepass_resolve_prog = buildPrepassResolveProg();
	}
}


bool OpenGLEngine::isSSAOEnabled() const
{
	return settings.ssao;
}


bool OpenGLEngine::openglDriverVendorIsIntel() const
{
	return StringUtils::containsString(::toLowerCase(opengl_vendor), "intel");
}


bool OpenGLEngine::openglDriverVendorIsATI() const
{
	return StringUtils::containsString(opengl_vendor, "ATI");
}


void OpenGLEngine::setShadowMappingDetail(OpenGLEngineSettings::ShadowMappingDetail level)
{
	this->settings.shadow_mapping_detail = level;

	if(this->settings.shadow_mapping)
	{
		getCurrentScene()->shadow_mapping = nullptr;
		getCurrentScene()->shadow_mapping = new ShadowMapping();
		getCurrentScene()->shadow_mapping->init(this);
		
		getCurrentScene()->shadow_mapping_frame_num = 0;
	}
}


// Matches index handling in setCurDebugTexIndex() below.
static const char* debug_pass_view_names[] = { 
	"none",
	"prepass colour", 
	"prepass normals", 
	"AO (sky irradiance fraction)", 
	"blurred AO", 
	"indirect illum",
	"blurred indirect illum", 
	"specular", 
	"specular refl roughness * trace dist",
	"cloud_texture",
	"cloud_env_texture",
	"blurred specular"
};

const char** OpenGLEngine::getDebugPassViewNames() const
{
	return debug_pass_view_names;
}


size_t OpenGLEngine::getDebugPassViewNamesSize() const
{
	return staticArrayNumElems(debug_pass_view_names);
}


void OpenGLEngine::setCurDebugTexIndex(int index)
{
	large_debug_overlay_ob->material.overlay_show_just_tex_rgb = false;
	large_debug_overlay_ob->material.overlay_show_just_tex_w   = false;

	if(index == 0)
	{
		// none - disable pass overlay drawing.
		large_debug_overlay_ob->draw = false;
	}
	else
	{
		large_debug_overlay_ob->draw = true;

		if(index == 1)
		{
			// prepass colour
			large_debug_overlay_ob->material.albedo_texture = current_scene->prepass_colour_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_rgb = true;
			large_debug_overlay_ob->material.overlay_show_just_tex_w = false;
		}
		else if(index == 2)
		{
			// prepass normals
			large_debug_overlay_ob->material.albedo_texture = current_scene->prepass_normal_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_rgb = true;
			large_debug_overlay_ob->material.overlay_show_just_tex_w = false;
		}
		else if(index == 3)
		{
			// AO (sky irradiance fraction)
			large_debug_overlay_ob->material.albedo_texture = current_scene->ssao_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_w = true;
		}
		else if(index == 4)
		{
			// blurred AO
			large_debug_overlay_ob->material.albedo_texture = current_scene->blurred_ssao_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_w = true;
		}
		else if(index == 5)
		{
			// indirect illum
			large_debug_overlay_ob->material.albedo_texture = current_scene->ssao_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_rgb = true;
		}
		else if(index == 6)
		{
			// blurred indirect illum
			large_debug_overlay_ob->material.albedo_texture = current_scene->blurred_ssao_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_rgb = true;
		}
		else if(index == 7)
		{
			// specular refl
			large_debug_overlay_ob->material.albedo_texture = current_scene->ssao_specular_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_rgb = true;
		}
		else if(index == 8)
		{
			// specular refl roughness * trace dist
			large_debug_overlay_ob->material.albedo_texture = current_scene->ssao_specular_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_w = true;
		}
		else if(index == 9)
		{
			// volumetric clouds
			large_debug_overlay_ob->material.albedo_texture = current_scene->cloud_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_rgb = true;
		}
		else if(index == 10)
		{
			// cloud env map
			large_debug_overlay_ob->material.albedo_texture = cloud_env_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_rgb = true;
		}
		else if(index == 11)
		{
			// blurred specular refl
			large_debug_overlay_ob->material.albedo_texture = current_scene->blurred_ssao_specular_texture;
			large_debug_overlay_ob->material.overlay_show_just_tex_rgb = true;
		}
	}
}


bool OpenGLEngine::shouldUseSharedTextures() const
{
	// Shared textures seem to crash using Intel drivers.
	return GL_EXT_memory_object_support && GL_EXT_memory_object_win32_support && !openglDriverVendorIsIntel();
}


// Add a debug visualisation of the shadow mapping frusta and AABBs to the scene.
void OpenGLEngine::showShadowMappingDebugAABBs()
{
	for(int ti=0; ti<ShadowMapping::numDynamicDepthTextures(); ++ti)
	{
		// Compute the 8 points making up the corner vertices of this slice of the view frustum
		float near_dist = (float)std::pow<double>(current_scene->shadow_mapping->getDynamicDepthTextureScaleMultiplier(), ti);
		float far_dist = near_dist * current_scene->shadow_mapping->getDynamicDepthTextureScaleMultiplier();
		if(ti == 0)
			near_dist = 0.01f;
		else
			near_dist = near_dist * 0.8f; // Corresponds to edge_dist = 0.8f * DEPTH_TEXTURE_SCALE_MULT; in phong_frag_shader.glsl.

		Vec4f frustum_verts_ws[8];
		calcCamFrustumVerts(near_dist, far_dist, frustum_verts_ws);

		const float line_rad = frustum_verts_ws[0].getDist(frustum_verts_ws[4]) * 0.004f;
		const Colour4f line_col(1,0,0,1);
		addDebugLinesForFrustum(frustum_verts_ws, /*translation=*/Vec4f(0.f), line_rad, line_col);
	}


	for(int ti=0; ti<ShadowMapping::numStaticDepthTextures(); ++ti)
	{
		// Half-width in x and y directions in metres of static depth texture at this cascade level.
		float w;
		if(current_scene->camera_type == OpenGLScene::CameraType_Perspective)
		{
			if(ti == 0)
				w = 64;
			else if(ti == 1)
				w = 256;
			else
				w = 1024;
		}
		else if(current_scene->camera_type == OpenGLScene::CameraType_Orthographic || current_scene->camera_type == OpenGLScene::CameraType_DiagonalOrthographic)
		{
			w = current_scene->use_sensor_width;
		}
		else
		{
			assert(0);
			w = 64;
		}

		float h = myMin(w, 256.f); // Half-height (in z direction)

		// Get a bounding AABB centered on camera.
		// Quantise camera coords to avoid shimmering artifacts when moving camera.
		const Vec4f campos_ws = this->getCameraPositionWS();
		const float quant_w = 10;
		const Vec4f cur_vol_centre(
			floor(campos_ws[0] / quant_w) * quant_w, 
			floor(campos_ws[1] / quant_w) * quant_w, 
			floor(campos_ws[2] / quant_w) * quant_w, 1.f);

		const Vec4f vol_centre = cur_vol_centre;

		Vec4f frustum_verts_ws[8];
		frustum_verts_ws[0] = vol_centre + Vec4f(-w,-w,-h,0);
		frustum_verts_ws[1] = vol_centre + Vec4f( w,-w,-h,0);
		frustum_verts_ws[2] = vol_centre + Vec4f( w,-w, h,0);
		frustum_verts_ws[3] = vol_centre + Vec4f(-w,-w, h,0);
		frustum_verts_ws[4] = vol_centre + Vec4f(-w, w,-h,0);
		frustum_verts_ws[5] = vol_centre + Vec4f( w, w,-h,0);
		frustum_verts_ws[6] = vol_centre + Vec4f( w, w, h,0);
		frustum_verts_ws[7] = vol_centre + Vec4f(-w, w, h,0);

		if(current_scene->terrain_z_query_handler)
		{
			const float terrain_min_z = current_scene->terrain_z_query_handler->getMinTerrainZForRegion(frustum_verts_ws[0][0], frustum_verts_ws[0][1], 2*w);
			for(int i=0; i<8; ++i)
				(frustum_verts_ws[i])[2] = myMax((frustum_verts_ws[i])[2], terrain_min_z);
		}

		const float line_rad = frustum_verts_ws[0].getDist(frustum_verts_ws[4]) * 0.004f;
		const Colour4f line_col(1,1,0,1);
		addDebugLinesForFrustum(frustum_verts_ws, /*translation=*/Vec4f(0.f), line_rad, line_col);
	}
}


void OpenGLEngine::shaderFileChanged() // Called by ShaderFileWatcherThread, from another thread.
{
	shader_file_changed = 1;
}


// Render objects with ob->draw_to_mask_map set, with a top-down camera view.
// botleft_pos is the coordinates of the bottom left of the view, and the view has width world_capture_width.
// mask_map_texture must be valid for binding to a framebuffer.
// We will render without depth testing or writing.
// This is used for rendering a vegetation map.
void OpenGLEngine::renderMaskMap(OpenGLTexture& mask_map_texture, const Vec2f& botleft_pos, float world_capture_width)
{
	OpenGLProgram::useNoPrograms(); // Unbind any programs before we start changing framebuffer and z-buffer options.

	// Some other code (e.g. Qt) may have bound some other buffer since the last draw() call.  So reset all this stuff.
	current_index_type = 0;
	current_bound_prog = NULL;
	current_bound_prog_index = std::numeric_limits<uint32>::max();
	current_bound_VAO = NULL;
	current_uniforms_ob = NULL;

	bindStandardTexturesToTextureUnits();

	if(mask_map_frame_buffer.isNull())
	{
		mask_map_frame_buffer = new FrameBuffer();
		mask_map_frame_buffer->attachTexture(mask_map_texture, GL_COLOR_ATTACHMENT0);

		if(!mask_map_frame_buffer->isComplete())
		{
			conPrint("Error: renderMaskMap(): framebuffer is not complete.");
			assert(0);
		}

		// Add overlay quad showing texture, for debugging
		/*{
			OverlayObjectRef tex_preview_overlay_ob =  new OverlayObject();
			tex_preview_overlay_ob->ob_to_world_matrix = Matrix4f::uniformScaleMatrix(0.95f) * Matrix4f::translationMatrix(-1, 0, 0);
			tex_preview_overlay_ob->material.albedo_linear_rgb = Colour3f(1.f);
			tex_preview_overlay_ob->material.albedo_texture = mask_map_tex;
			tex_preview_overlay_ob->mesh_data = this->unit_quad_meshdata;
			addOverlayObject(tex_preview_overlay_ob);
		}*/
	}

	mask_map_frame_buffer->attachTexture(mask_map_texture, GL_COLOR_ATTACHMENT0);

	mask_map_frame_buffer->bindForDrawing();
	mask_map_frame_buffer->setSingleDrawBuffer(GL_COLOR_ATTACHMENT0);

	glClearColor(0, 0, 0, 1);
	glClear(GL_COLOR_BUFFER_BIT);

	glDisable(GL_DEPTH_TEST);
	glDisable(GL_CULL_FACE); // Disable backface culling
	glDepthMask(GL_FALSE); // Don't write to z-buffer, depth not needed.
	
	const Matrix4f reverse_z_matrix = getReverseZMatrixOrIdentity(); // Needed to avoid clipping
	Matrix4f proj_matrix = reverse_z_matrix * orthoMatrix(
		botleft_pos.x, // left
		botleft_pos.x + world_capture_width, // right
		botleft_pos.y, // bottom
		botleft_pos.y + world_capture_width, // top
		-100000.0, // z_near,
		 100000.0  // z_far
	);

	// Because we are rendering from a top-down view, world space coords match view/camera space (ground plane is the x-y plane)
	const Matrix4f view_matrix = Matrix4f::identity();

	const js::AABBox frustum_aabb(
		Vec4f(botleft_pos.x, botleft_pos.y, -100000.0, 1),
		Vec4f(botleft_pos.x + world_capture_width, botleft_pos.y + world_capture_width, 100000.0, 1));

	const Planef clip_planes[4] = { // in world space
		Planef(Vec4f(-1,0,0,0), -botleft_pos.x), // left plane.  Note that dist is along vector (with negative component).
		Planef(Vec4f( 1,0,0,0), botleft_pos.x + world_capture_width), // right
		Planef(Vec4f(0,-1,0,0), -botleft_pos.y), // bottom plane..  Note that dist is along vector (with negative component).
		Planef(Vec4f(0, 1,0,0), botleft_pos.y + world_capture_width) // top
	};

	//================= Update shared vert uniforms buffer =================
	// Just set the uniforms that the outline shaders need. (don't need shadow_texture_matrix)
	{
		SharedVertUniforms uniforms;
		uniforms.proj_matrix = proj_matrix;
		uniforms.view_matrix = view_matrix;

		uniforms.campos_ws = current_scene->cam_to_world.getColumn(3);
		uniforms.vert_sundir_ws = current_scene->sun_dir;
		uniforms.grass_pusher_sphere_pos = current_scene->grass_pusher_sphere_pos;
		uniforms.vert_uniforms_time = current_time;
		uniforms.wind_strength = current_scene->wind_strength;

		this->shared_vert_uniform_buf_ob->updateData(/*dest offset=*/0, &uniforms, sizeof(SharedVertUniforms));;
	}


	// Use outline shader (the shader that draws the flat colour for the object, before edge detection)
	glViewport(0, 0, (int)mask_map_texture.xRes(), (int)mask_map_texture.yRes()); // Make viewport same size as texture.

	const GLObjectRef* const current_scene_obs = current_scene->objects.vector.data();
	const size_t current_scene_obs_size        = current_scene->objects.vector.size();
	for(size_t q=0; q<current_scene_obs_size; ++q)
	{
		// Prefetch cachelines containing the variables we need for objects N places ahead in the array.
		if(q + 16 < current_scene_obs_size)
		{	
			_mm_prefetch((const char*)(&current_scene_obs[q + 16]->aabb_ws), _MM_HINT_T0);
			_mm_prefetch((const char*)(&current_scene_obs[q + 16]->aabb_ws) + 64, _MM_HINT_T0);
		}

		const GLObject* const ob = current_scene_obs[q].ptr();
		if(ob->draw_to_mask_map && AABBIntersectsFrustum(clip_planes, staticArrayNumElems(clip_planes), frustum_aabb, ob->aabb_ws))
		{
			const OpenGLMeshRenderData& mesh_data = *ob->mesh_data;

			const OpenGLProgram* use_prog = mesh_data.usesSkinning() ? outline_prog_with_skinning.ptr() : outline_prog_no_skinning.ptr();

			const bool program_changed = checkUseProgram(use_prog);
			if(program_changed)
				setSharedUniformsForProg(*use_prog, view_matrix, proj_matrix);
			bindMeshData(*ob); // Bind the mesh data, which is the same for all batches.
			for(uint32 z = 0; z < mesh_data.batches.size(); ++z)
				drawBatch(*ob, outline_solid_mat, *use_prog, mesh_data, mesh_data.batches[z], /*batch_index=*/z); // Draw object with outline_mat.
		}
	}


	VAO::unbind(); // Unbind any bound VAO, so that it's vertex and index buffers don't get accidentally overridden.
	current_bound_VAO = NULL;
	OpenGLProgram::useNoPrograms();

	glDepthMask(GL_TRUE); // Restore writing to z-buffer.
	glEnable(GL_DEPTH_TEST); // Restore
	glViewport(0, 0, current_scene->viewport_w, current_scene->viewport_h); // Restore viewport
}


static void addMemUsageForTexture(GLMemUsage& usage, const OpenGLTexture* tex)
{
	usage.texture_gpu_usage += tex->getTotalStorageSizeB();

	if(tex->texture_data)
		usage.texture_cpu_usage += tex->texture_data->totalCPUMemUsage();
}


GLMemUsage OpenGLEngine::getTotalMemUsage() const
{
	GLMemUsage sum;

	for(auto it=scenes.begin(); it != scenes.end(); ++it)
	{
		Reference<OpenGLScene> scene = *it;
		sum += scene->getTotalMemUsage();
	}

	//----------- opengl_textures  ----------
	for(auto i = opengl_textures.begin(); i != opengl_textures.end(); ++i)
	{
		const OpenGLTexture* tex = i->second.value.ptr();
		
		addMemUsageForTexture(sum, tex);
	}

	// Get sum memory usage of unused (cached) textures.
	sum.sum_unused_tex_gpu_usage = 0;
	sum.sum_unused_tex_cpu_usage = 0;
	for(auto i = opengl_textures.begin(); i != opengl_textures.end(); ++i) // For all items (used and unused):
	{
		if(!opengl_textures.isItemUsed(i->second)) // If item is not used:
		{
			const OpenGLTexture* tex = i->second.value.ptr();

			const size_t tex_gpu_usage = tex->getTotalStorageSizeB();
			sum.sum_unused_tex_gpu_usage += tex_gpu_usage;

			if(tex->texture_data.nonNull())
				sum.sum_unused_tex_cpu_usage += tex->texture_data->totalCPUMemUsage();
		}
	}

	return sum;
}


std::string OpenGLEngine::getDiagnostics() const
{
	std::string s;
	s += "Objects: " + toString(current_scene->objects.size()) + "\n";
	s += "Transparent objects: " + toString(current_scene->transparent_objects.size()) + "\n";
	s += "Lights: " + toString(current_scene->lights.size()) + "\n";

	s += "Num obs in view frustum: " + toString(last_num_obs_in_frustum) + "\n";
	s += "\n";
	s += "Num prog changes: " + toString(last_num_prog_changes) + "\n";
	s += "Num VAO binds: " + toString(last_num_vao_binds) + "\n";
	s += "Num VBO binds: " + toString(last_num_vbo_binds) + "\n";
	s += "Num face culling changes: " + toString(last_num_face_culling_changes) + "\n";
	s += "Num index buf binds: " + toString(last_num_index_buf_binds) + "\n";
	s += "Num batches drawn: " + toString(last_num_batches_bound) + "\n";
	s += "Num alpha test batches drawn: " + toString(last_num_alpha_test_batches) + "\n";
	s += "tris drawn: " + uInt32ToStringCommaSeparated(last_num_indices_drawn / 3) + "\n";
	s += "\n";
	s += "Num multi-draw-indirect calls: " + toString(num_multi_draw_indirect_calls) + "\n";
	s += "\n";
	s += "depth draw num prog changes: " + toString(depth_draw_last_num_prog_changes) + "\n";
	s += "depth draw num face culling changes: " + toString(depth_draw_last_num_face_culling_changes) + "\n";
	s += "depth draw num VAO binds: " + toString(depth_draw_last_num_vao_binds) + "\n";
	s += "depth draw num VBO binds: " + toString(depth_draw_last_num_vbo_binds) + "\n";
	s += "depth draw num batches drawn: " + toString(depth_draw_last_num_batches_bound) + "\n";
	s += "depth draw tris drawn: " + uInt32ToStringCommaSeparated(depth_draw_last_num_indices_drawn / 3) + "\n";
	s += "\n";
	s += "decal batches drawn: " + toString(last_num_decal_batches_drawn) + "\n";
	s += "\n";

	s += "FPS: " + doubleToStringNDecimalPlaces(last_fps, 1) + "\n";
	s += "last_anim_update_duration: " + doubleToStringNSigFigs(last_anim_update_duration * 1.0e3, 4) + " ms\n";
	s += "Processed " + toString(last_num_animated_obs_processed) + " / " + toString(current_scene->animated_objects.size()) + " animated obs\n";
	s += "draw_CPU_time: " + doubleToStringNSigFigs(last_draw_CPU_time * 1.0e3, 4) + " ms\n"; 
	s += "last_draw_opaque_sort_time: " + doubleToStringNSigFigs(last_draw_opaque_sort_time * 1.0e3, 4) + " ms\n"; 
	s += "\n";
	s += "----GPU times----\n";
	if(dynamic_depth_draw_gpu_timer)
	{
		s += "dynamic depth draw: " + doubleToStringNSigFigs(dynamic_depth_draw_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "static depth draw : " + doubleToStringNSigFigs(static_depth_draw_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "pre-pass          : " + doubleToStringNSigFigs(col_and_depth_pre_pass_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "compute SSAO      : " + doubleToStringNSigFigs(compute_ssao_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "blur SSAO         : " + doubleToStringNSigFigs(blur_ssao_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "draw opaque obs   : " + doubleToStringNSigFigs(draw_opaque_obs_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "draw water        : " + doubleToStringNSigFigs(draw_water_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "decal copy buffers: " + doubleToStringNSigFigs(decal_copy_buffers_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "bloom             : " + doubleToStringNSigFigs(bloom_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "fog post-process  : " + doubleToStringNSigFigs(fog_post_process_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "final imaging     : " + doubleToStringNSigFigs(final_imaging_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "overlay obs       : " + doubleToStringNSigFigs(draw_overlays_gpu_timer->getLastTimeElapsed() * 1.0e3, 4) + " ms\n";
		s += "total             : " + doubleToStringNSigFigs(last_total_draw_GPU_time * 1.0e3, 4) + " ms\n";
	}
	else
		s += "GPU timers not created.\n";
	s += "\n";

	s += "Total GPU mem usage: " + getMBSizeString(this->getTotalGPUMemAllocated()) + "\n";

	const GLMemUsage mem_usage = this->getTotalMemUsage();
	s += "geometry CPU mem usage: " + getNiceByteSize(mem_usage.geom_cpu_usage) + "\n";
	s += "geometry GPU mem usage: " + getNiceByteSize(mem_usage.geom_gpu_usage) + "\n";

	const size_t tex_usage_GPU_active = mem_usage.texture_gpu_usage - mem_usage.sum_unused_tex_gpu_usage;
	const size_t tex_usage_CPU_active = mem_usage.texture_cpu_usage - mem_usage.sum_unused_tex_cpu_usage;

	s += "Textures: " + toString(opengl_textures.numUsedItems()) + " / " + toString(opengl_textures.numUnusedItems()) + " / " + toString(opengl_textures.size()) + " (active / cached / total)\n";
	s += "Textures CPU mem: " + getMBSizeString(tex_usage_CPU_active) + " / " + getMBSizeString(mem_usage.sum_unused_tex_cpu_usage) + " / " + getMBSizeString(mem_usage.texture_cpu_usage) + " (active / cached / total)\n";
	s += "Textures GPU mem: " + getMBSizeString(tex_usage_GPU_active) + " / " + getMBSizeString(mem_usage.sum_unused_tex_gpu_usage) + " / " + getMBSizeString(mem_usage.texture_gpu_usage) + " (active / cached / total)\n";

	
	if(false)
	{
		// Print out textures with mem usage.
		s += "------------------------ texture GPU usage ------------------------\n";
		for(auto i = opengl_textures.begin(); i != opengl_textures.end(); ++i)
		{
			const OpenGLTexture* tex = i->second.value.ptr();
		
			s += ::rightSpacePad(FileUtils::getFilename(std::string(tex->key)).substr(0, 40) + ": ", 40) + uInt32ToStringCommaSeparated((uint32)tex->getTotalStorageSizeB()) + " B\n";
		}
		s += "------------------------------------------------------------------\n";
	}

	s += "num bindless resident: " + toString(OpenGLTexture::getNumResidentTextures()) + "\n";

	//s += "---- VBO pool ----\n";
	//s += getMBSizeString(vbo_pool.getAllocatedSpace()) + " / " + getMBSizeString(vbo_pool.getFreeSpace()) + " / " + getMBSizeString(vbo_pool.getAllocatedSpace() + vbo_pool.getFreeSpace()) + " (used / free / total)\n";
	//s += "---- PBO pool ----\n";
	//s += getMBSizeString(pbo_pool.getAllocatedSpace()) + " / " + getMBSizeString(pbo_pool.getFreeSpace()) + " / " + getMBSizeString(pbo_pool.getAllocatedSpace() + pbo_pool.getFreeSpace()) + " (used / free / total)\n";
	
	if(per_ob_vert_data_buffer.nonNull())
		s += "per-ob vert buf size: " + toString(per_ob_vert_data_buffer->byteSize() / sizeof(PerObjectVertUniforms)) + " (" + getNiceByteSize(per_ob_vert_data_buffer->byteSize()) + ")\n";
	if(phong_buffer.nonNull())
		s += "phong_buffer size: " + toString(phong_buffer->byteSize() / sizeof(PhongUniforms)) + " (" + getNiceByteSize(phong_buffer->byteSize()) + ")\n";
	if(joint_matrices_ssbo.nonNull())
		s += "joint matrices size: " + toString(joint_matrices_ssbo->byteSize() / sizeof(Matrix4f)) + " (" + getNiceByteSize(joint_matrices_ssbo->byteSize()) + "\n";
	
	s += "OpenGL vendor: " + opengl_vendor + "\n";
	s += "OpenGL renderer: " + opengl_renderer + "\n";
	s += "OpenGL version: " + opengl_version + "\n";
	s += "GLSL version: " + glsl_version + "\n";
	s += "texture s3tc support: " + boolToString(texture_compression_s3tc_support) + "\n";
	s += "texture ETC support: " + boolToString(texture_compression_ETC_support) + "\n";
	s += "texture BC6H support: " + boolToString(texture_compression_BC6H_support) + "\n";
	s += "GL_KHR_parallel_shader_compile: " + boolToString(parallel_shader_compile_support) + "\n";
#if EMSCRIPTEN
	s += "EXT_color_buffer_float_support: " + boolToString(EXT_color_buffer_float_support) + "\n";
#endif
	s += "max_texture_size: " + toString(max_texture_size) + "\n";
	s += "using bindless textures: " + boolToString(use_bindless_textures) + "\n";
	s += "using multi-draw-indirect: " + boolToString(use_multi_draw_indirect) + "\n";
	s += "using ob and mat data GPU-resident: " + boolToString(use_ob_and_mat_data_gpu_resident) + "\n";
	s += "using reverse z: " + boolToString(use_reverse_z) + "\n";
	s += "SSBO support: " + boolToString(GL_ARB_shader_storage_buffer_object_support) + "\n";
	s += "total available GPU mem (nvidia): " + getNiceByteSize(total_available_GPU_mem_B) + "\n";
	s += "total available GPU VBO mem (amd): " + getNiceByteSize(total_available_GPU_VBO_mem_B) + "\n";
	s += "settings.ssao: " + boolToString(settings.ssao) + "\n";

	if(current_scene->main_colour_renderbuffer)
		s += "main_colour_renderbuffer (offscreen): " + toString(current_scene->main_colour_renderbuffer->xRes()) + " x " + toString(current_scene->main_colour_renderbuffer->yRes()) + ", MSAA samples: " + toString(current_scene->main_colour_renderbuffer->MSAASamples()) + "\n";
	else
		s += "main_colour_renderbuffer (offscreen): Not used\n";
	s += "viewport dims: " + toString(current_scene->viewport_w) + " x " + toString(current_scene->viewport_h) + ", MSAA samples: " + toString(settings.msaa_samples) + "\n";

	s += "Programs: " + toString(next_program_index) + "\n";

	s += vert_buf_allocator->getDiagnostics();

	return s;
}


std::string OpenGLEngine::getTopTexturesDiagnostics(size_t max_num_textures) const
{
	struct TexEntry
	{
		const OpenGLTexture* tex;
		size_t gpu_B;
		size_t cpu_B;
	};

	std::vector<TexEntry> entries;
	entries.reserve(opengl_textures.size());
	for(auto it = opengl_textures.begin(); it != opengl_textures.end(); ++it)
	{
		const OpenGLTexture* tex = it->second.value.ptr();
		if(tex)
		{
			TexEntry e;
			e.tex = tex;
			e.gpu_B = tex->getTotalStorageSizeB();
			e.cpu_B = tex->texture_data.nonNull() ? tex->texture_data->totalCPUMemUsage() : 0;
			entries.push_back(e);
		}
	}

	std::sort(entries.begin(), entries.end(), [](const TexEntry& a, const TexEntry& b) {
		return a.gpu_B > b.gpu_B;
	});

	std::string s;
	const size_t n = myMin(entries.size(), max_num_textures);
	for(size_t i = 0; i < n; ++i)
	{
		const OpenGLTexture* tex = entries[i].tex;
		std::string name = FileUtils::getFilename(std::string(tex->key));
		if(name.empty())
			name = std::string(tex->key);
		if(name.size() > 42)
			name = name.substr(0, 39) + "...";

		s += "  " + ::rightSpacePad(name, 44) +
			::rightSpacePad(getMBSizeString(entries[i].gpu_B), 10) +
			" " + toString(tex->xRes()) + "x" + toString(tex->yRes()) +
			" " + std::string(textureFormatString(tex->getFormat()));
		if(entries[i].cpu_B > 0)
			s += " (CPU " + getMBSizeString(entries[i].cpu_B) + ")";
		s += "\n";
	}
	return s;
}


OpenGLEngine::GPUPassTimes OpenGLEngine::getLastGPUPassTimes() const
{
	GPUPassTimes t;
	std::memset(&t, 0, sizeof(t));
	if(dynamic_depth_draw_gpu_timer)
	{
		t.dynamic_depth_draw	= dynamic_depth_draw_gpu_timer->getLastTimeElapsed();
		t.static_depth_draw		= static_depth_draw_gpu_timer->getLastTimeElapsed();
		t.pre_pass				= col_and_depth_pre_pass_gpu_timer->getLastTimeElapsed();
		t.compute_ssao			= compute_ssao_gpu_timer->getLastTimeElapsed();
		t.blur_ssao				= blur_ssao_gpu_timer->getLastTimeElapsed();
		t.draw_opaque_obs		= draw_opaque_obs_gpu_timer->getLastTimeElapsed();
		t.draw_water			= draw_water_gpu_timer->getLastTimeElapsed();
		t.decal_copy_buffers	= decal_copy_buffers_timer->getLastTimeElapsed();
		t.bloom					= bloom_gpu_timer->getLastTimeElapsed();
		t.fog_post_process		= fog_post_process_gpu_timer->getLastTimeElapsed();
		t.final_imaging			= final_imaging_gpu_timer->getLastTimeElapsed();
		t.overlay_obs			= draw_overlays_gpu_timer->getLastTimeElapsed();
	}
	t.total = last_total_draw_GPU_time;
	return t;
}


OpenGLEngine::DrawCounts OpenGLEngine::getLastDrawCounts() const
{
	DrawCounts c;
	c.num_obs_in_frustum					= (uint32)last_num_obs_in_frustum;
	c.num_batches_drawn						= last_num_batches_bound;
	c.num_prog_changes						= last_num_prog_changes;
	c.num_tris_drawn						= last_num_indices_drawn / 3;
	c.depth_num_batches_drawn				= depth_draw_last_num_batches_bound;
	c.depth_num_tris_drawn					= depth_draw_last_num_indices_drawn / 3;
	c.num_multi_draw_indirect_calls			= num_multi_draw_indirect_calls; // Reset at the start of each draw(), so this is from the last frame.
	c.num_phong_uniform_buf_updates			= num_phong_uniform_buf_updates;
	c.num_phong_uniform_buf_updates_skipped = num_phong_uniform_buf_updates_skipped;
	c.num_phong_texture_sets_bound			= num_phong_texture_sets_bound;
	c.num_phong_texture_sets_already_bound	= num_phong_texture_sets_already_bound;
	c.num_opaque_frag_invocations			= count_opaque_frag_invocations ? last_num_opaque_frag_invocations : 0;
	return c;
}


bool OpenGLEngine::setOpaqueFragInvocationCountingEnabled(bool enabled)
{
#if !defined(OSX) && !defined(EMSCRIPTEN)
	if(enabled && !GL_ARB_pipeline_statistics_query_support)
		return false;

	if(enabled && (opaque_frag_invocations_query == 0))
		glGenQueries(1, &opaque_frag_invocations_query);

	count_opaque_frag_invocations = enabled;
	last_num_opaque_frag_invocations = 0; // So a count from an earlier period of counting isn't returned.
	return true;
#else
	return !enabled;
#endif
}


void OpenGLEngine::setProfilingEnabled(bool enable)
{
	if(enable)
	{
#if defined(OSX)
		// Queries not supported
		conPrint("GPU profiling not available on Mac.");
#elif EMSCRIPTEN
		if(EXT_disjoint_timer_query_webgl2_support)
			query_profiling_enabled = true;
		else
			conPrint("GPU profiling not available in Emscripten without EXT_disjoint_timer_query_webgl2 support.");
#else
		query_profiling_enabled = true;
#endif

		if(query_profiling_enabled)
			checkCreateProfilingQueries();
	}
	else
	{
		query_profiling_enabled = false;
	}
}


static std::string errorCodeString(GLenum code)
{
	switch(code)
	{
		case GL_INVALID_ENUM: return "GL_INVALID_ENUM";
		case GL_INVALID_VALUE: return "GL_INVALID_VALUE";
		case GL_INVALID_OPERATION: return "GL_INVALID_OPERATION";
		case GL_INVALID_FRAMEBUFFER_OPERATION: return "GL_INVALID_FRAMEBUFFER_OPERATION";
		case GL_OUT_OF_MEMORY: return "GL_OUT_OF_MEMORY";
		//case GL_STACK_UNDERFLOW: return "GL_STACK_UNDERFLOW";
		//case GL_STACK_OVERFLOW: return "GL_STACK_OVERFLOW";
		default: return "[Unknown]";
	}
}


void doCheckForOpenGLErrorsAtLocation(long line, const char* file)
{
	GLenum code = glGetError();
	if(code != GL_NO_ERROR)
	{
		conPrint("OpenGL error detected at " + std::string(file) + ", line " + toString((int)line) + ": " + errorCodeString(code));
		assert(0);
	}
}


void checkForOpenGLErrors()
{
	GLenum code = glGetError();
	if(code != GL_NO_ERROR)
	{
		conPrint("OpenGL error detected: " + errorCodeString(code));
		assert(0);
	}
}
