/*=====================================================================
ParticleRenderer.cpp
--------------------
Copyright Glare Technologies Limited 2026 -
=====================================================================*/
#include "ParticleRenderer.h"


#include "IncludeOpenGL.h"
#include "OpenGLEngine.h"
#include "OpenGLProgram.h"
#include "OpenGLShader.h"
#include "OpenGLTexture.h"
#include "VAO.h"
#include "VBO.h"
#include "../maths/Matrix4f.h"
#include "../maths/PCG32.h"
#include "../maths/mathstypes.h"
#include "../utils/Exception.h"
#include "../utils/MemAlloc.h"
#include "../utils/RefCounted.h"
#include "../utils/StringUtils.h"
#include "../utils/Vector.h"
#include <algorithm>
#include <cmath>
#include <cstring>
#include <tracy/Tracy.hpp>


/*
The layout of one particle in a state buffer.  This is fixed by the order of the transform feedback varyings the update
program is linked with, since GL_INTERLEAVED_ATTRIBS packs the captures tightly in that order - see
transform_feedback_varyings below and particle_update_vert_shader.glsl.

	offset  type   field
	 0      vec3   position (world space)
	12      float  age_frac: 0 at birth, 1 at death.  2 to 3 during a hidden life, see ParticleEmitterSettings::emission_frac
	16      vec3   velocity (world space)
	28      float  1 / total lifetime in s
	32      uint   RNG state

The stride isn't a multiple of 16, which costs a little on the read: it's the packing the linker chooses, and matching
it is cheaper than padding the varyings out with a dummy component the shader would have to write.
*/
static const uint32 particle_stride_B = 36;
static const uint32 pos_offset_B = 0;
static const uint32 age_frac_offset_B = 12;
static const uint32 vel_offset_B = 16;
static const uint32 inv_total_life_offset_B = 28;
static const uint32 rng_state_offset_B = 32;

// Attribute locations in the simulation program.  One attribute per state field; the shader reads all of them.
static const int update_position_loc = 0;
static const int update_age_frac_loc = 1;
static const int update_velocity_loc = 2;
static const int update_inv_total_life_loc = 3;
static const int update_rng_state_loc = 4;

// Attribute locations in the draw program.  The quad corner is per vertex, the other two per instance; the draw pass
// has no use for the remaining state fields, so they get no attribute.
static const int draw_corner_loc = 0;
static const int draw_particle_pos_loc = 1;
static const int draw_particle_age_frac_loc = 2;

// The longest step the simulation will take, in seconds.  A frame that took longer than this - a stall, a breakpoint,
// a backgrounded tab - advances the particles by this much instead, which slows them down rather than scattering them.
static const float max_timestep = 0.1f;


ParticleEmitter::ParticleEmitter()
:	removed(false),
	num_particles(0),
	cur_state(0),
	simulated_time(0)
{}


ParticleEmitter::~ParticleEmitter()
{}


ParticleEmitterSettings::ParticleEmitterSettings()
:	num_particles(4096),
	emitter_pos_ws(0, 0, 0, 1),
	emit_radius(0.1f),
	emit_half_axis_ws(0, 0, 0, 0),
	emission_frac(1.f),
	wrap(false),
	initial_vel_ws(0, 0, 2.f, 0),
	vel_spread(0.5f),
	accel_ws(0, 0, -9.81f, 0),
	drag(0.2f),
	min_life(1.f),
	max_life(3.f),
	start_radius(0.05f),
	end_radius(0.2f),
	start_albedo(0.f), // A hot spark that fades out: emission only.
	end_albedo(0.f),
	start_alpha(0.f),
	end_alpha(0.f),
	start_emission(4.f, 2.f, 0.5f),
	end_emission(0.f),
	burst(false)
{}


ParticleEmitterSettings::~ParticleEmitterSettings() = default;
ParticleEmitterSettings::ParticleEmitterSettings(const ParticleEmitterSettings& other) = default;
ParticleEmitterSettings& ParticleEmitterSettings::operator = (const ParticleEmitterSettings& other) = default;


ParticleRenderer::ParticleRenderer(OpenGLEngine& opengl_engine_)
:	opengl_engine(&opengl_engine_),
	uniform_locs_valid(false),
	last_think_time(-1.f)
{}


ParticleRenderer::~ParticleRenderer()
{}


void ParticleRenderer::buildShadersIfNeeded()
{
	if(update_prog.nonNull())
		return;

	const std::string shader_dir = opengl_engine->getShadersDir();
	const std::string version_directive = opengl_engine->getVersionDirective();

	// The simulation shaders are self-contained - they don't use the engine's uniform blocks or any of frag_utils.glsl -
	// so they're built without the engine's preprocessor defines.  That also keeps them off the mediump default those
	// defines set for WebGL, which is too coarse for world-space particle positions; the shaders ask for highp instead.
	// The draw program does use the engine's lighting, so the engine builds it.
	const std::string no_defines;

	{
		OpenGLProgramExtraArgs extra_args;
		extra_args.input_vert_attribute_bindings.push_back(OpenGLProgramExtraArgs::AttributeBinding({"position_in",        update_position_loc}));
		extra_args.input_vert_attribute_bindings.push_back(OpenGLProgramExtraArgs::AttributeBinding({"age_frac_in",        update_age_frac_loc}));
		extra_args.input_vert_attribute_bindings.push_back(OpenGLProgramExtraArgs::AttributeBinding({"velocity_in",        update_velocity_loc}));
		extra_args.input_vert_attribute_bindings.push_back(OpenGLProgramExtraArgs::AttributeBinding({"inv_total_life_in",  update_inv_total_life_loc}));
		extra_args.input_vert_attribute_bindings.push_back(OpenGLProgramExtraArgs::AttributeBinding({"rng_state_in",       update_rng_state_loc}));

		// Order matters: this is the order the captured fields are packed into the state buffer in, which is what the
		// offsets at the top of this file describe.
		extra_args.transform_feedback_varyings.push_back("out_position");
		extra_args.transform_feedback_varyings.push_back("out_age_frac");
		extra_args.transform_feedback_varyings.push_back("out_velocity");
		extra_args.transform_feedback_varyings.push_back("out_inv_total_life");
		extra_args.transform_feedback_varyings.push_back("out_rng_state");

		// The simulation pass discards rasterisation, so the fragment shader never runs.  It's attached because WebGL 2
		// won't link a program without one, where desktop OpenGL is happy to link a vertex-only feedback program.
		update_prog = new OpenGLProgram(
			"particle update prog",
			new OpenGLShader(shader_dir + "/particle_update_vert_shader.glsl", version_directive, no_defines, GL_VERTEX_SHADER),
			new OpenGLShader(shader_dir + "/particle_update_frag_shader.glsl", version_directive, no_defines, GL_FRAGMENT_SHADER),
			opengl_engine->getAndIncrNextProgramIndex(),
			/*wait_for_build_to_complete=*/!opengl_engine->parallel_shader_compile_support,
			extra_args
		);
	}
	opengl_engine->addProgram(update_prog);

	{
		OpenGLProgramExtraArgs extra_args;
		extra_args.input_vert_attribute_bindings.push_back(OpenGLProgramExtraArgs::AttributeBinding({"corner_in",             draw_corner_loc}));
		extra_args.input_vert_attribute_bindings.push_back(OpenGLProgramExtraArgs::AttributeBinding({"particle_pos_in",       draw_particle_pos_loc}));
		extra_args.input_vert_attribute_bindings.push_back(OpenGLProgramExtraArgs::AttributeBinding({"particle_age_frac_in",  draw_particle_age_frac_loc}));

		draw_prog = opengl_engine->buildParticleDrawProgram(extra_args);
	}

	// The quad the draw pass instances, as a triangle strip: 4 corners in [-1, 1]^2, with no index buffer needed.
	const float quad_corners[4 * 2] = {
		-1, -1,
		 1, -1,
		-1,  1,
		 1,  1
	};
	quad_vbo = new VBO(quad_corners, sizeof(quad_corners));
}


bool ParticleRenderer::getUniformLocationsIfNeeded()
{
	if(uniform_locs_valid)
		return true;

	// Uniform locations can only be queried once linking has finished, which with parallel shader compilation is some
	// frames after the programs were created.
	if(update_prog.isNull() || !update_prog->isBuilt() || !draw_prog->isBuilt())
		return false;

	update_locs.timestep        = update_prog->getUniformLocation("timestep");
	update_locs.emitter_pos_ws  = update_prog->getUniformLocation("emitter_pos_ws");
	update_locs.emit_radius     = update_prog->getUniformLocation("emit_radius");
	update_locs.emit_half_axis_ws = update_prog->getUniformLocation("emit_half_axis_ws");
	update_locs.emission_frac   = update_prog->getUniformLocation("emission_frac");
	update_locs.wrap            = update_prog->getUniformLocation("wrap");
	update_locs.inv_wrap_width  = update_prog->getUniformLocation("inv_wrap_width");
	update_locs.initial_vel_ws  = update_prog->getUniformLocation("initial_vel_ws");
	update_locs.vel_spread      = update_prog->getUniformLocation("vel_spread");
	update_locs.accel_ws        = update_prog->getUniformLocation("accel_ws");
	update_locs.drag            = update_prog->getUniformLocation("drag");
	update_locs.min_life        = update_prog->getUniformLocation("min_life");
	update_locs.max_life        = update_prog->getUniformLocation("max_life");
	update_locs.respawn         = update_prog->getUniformLocation("respawn");

	draw_locs.view_matrix       = draw_prog->getUniformLocation("view_matrix");
	draw_locs.proj_matrix       = draw_prog->getUniformLocation("proj_matrix");
	draw_locs.start_radius      = draw_prog->getUniformLocation("start_radius");
	draw_locs.end_radius        = draw_prog->getUniformLocation("end_radius");
	draw_locs.start_albedo_alpha = draw_prog->getUniformLocation("start_albedo_alpha");
	draw_locs.end_albedo_alpha   = draw_prog->getUniformLocation("end_albedo_alpha");
	draw_locs.start_emission     = draw_prog->getUniformLocation("start_emission");
	draw_locs.end_emission       = draw_prog->getUniformLocation("end_emission");
	draw_locs.use_texture        = draw_prog->getUniformLocation("use_texture");

	uniform_locs_valid = true;
	return true;
}


// A point drawn uniformly from the unit ball, with w = 0.  The same construction as rngNextPointInUnitBall() in particle_update_vert_shader.glsl.
static Vec4f pointInUnitBall(PCG32& rng)
{
	const float z = rng.unitRandom() * 2 - 1;
	const float phi = rng.unitRandom() * Maths::get2Pi<float>();
	const float radius = std::pow(rng.unitRandom(), 1.f / 3.f);
	const float sin_theta = std::sqrt(myMax(0.f, 1 - z * z));
	return Vec4f(sin_theta * std::cos(phi), sin_theta * std::sin(phi), z, 0) * radius;
}


// A point drawn uniformly from the cube [-1, 1]^3, with w = 0.  The same construction as rngNextPointInUnitCube() in particle_update_vert_shader.glsl.
static Vec4f pointInUnitCube(PCG32& rng)
{
	const float x = rng.unitRandom() * 2 - 1;
	const float y = rng.unitRandom() * 2 - 1;
	const float z = rng.unitRandom() * 2 - 1;
	return Vec4f(x, y, z, 0);
}


// Wraps the x, y and z components of v into [-width/2, width/2).  w stays 0 if it's 0.  The same as wrapIntoBox() in particle_update_vert_shader.glsl.
static Vec4f wrapIntoBox(const Vec4f& v, float width, float inv_width)
{
	return v - floor(v * inv_width + Vec4f(0.5f)) * width;
}


// Approximately normally distributed, with mean 0 and standard deviation 1: the sum of 4 uniform randoms (Irwin-Hall),
// centred and scaled.  Bounded to +-2 sqrt(3) (about 3.46 standard deviations).
// The same construction as rngNextApproxGaussian() in particle_update_vert_shader.glsl.
static float approxGaussian(PCG32& rng)
{
	const float sum = rng.unitRandom() + rng.unitRandom() + rng.unitRandom() + rng.unitRandom();
	return (sum - 2) * 1.7320508f; // Sum has mean 2 and variance 4/12, so scale by sqrt(3).
}


// Builds the initial contents of a state buffer.  For a continuous emitter: a pool of particles spread over random points
// in their lives, so the emitter starts up already running instead of emitting its whole pool at once and then going
// quiet for a lifetime.  For a burst: every particle at age 0, at its spawn point, which is exactly that all-at-once start.
static void makeInitialParticleState(const ParticleEmitterSettings& settings, js::Vector<uint8, 16>& data_out)
{
	data_out.resizeNoCopy((size_t)settings.num_particles * particle_stride_B);

	PCG32 rng(/*initstate=*/1, /*initseq=*/1);

	const bool wrap = settings.wrap && (settings.emit_radius > 0);
	const float wrap_width = 2 * settings.emit_radius;
	const float inv_wrap_width = wrap ? (1 / wrap_width) : 0.f;

	for(int i=0; i<settings.num_particles; ++i)
	{
		uint8* const p = data_out.data() + (size_t)i * particle_stride_B;

		// Spawn point uniform in a ball (or a cube if wrapping), velocity offset approximately Gaussian, matching what the shader does.
		Vec4f spawn_pos = settings.emitter_pos_ws + (wrap ? pointInUnitCube(rng) : pointInUnitBall(rng)) * settings.emit_radius;
		if(!wrap)
			spawn_pos += settings.emit_half_axis_ws * (rng.unitRandom() * 2 - 1);
		const Vec4f vel_offset(approxGaussian(rng), approxGaussian(rng), approxGaussian(rng), 0);
		const Vec4f vel = settings.initial_vel_ws + vel_offset * settings.vel_spread;

		const float total_life = settings.min_life + rng.unitRandom() * (settings.max_life - settings.min_life);
		const float age_frac = settings.burst ? 0.f : rng.unitRandom();
		const float age = age_frac * total_life;

		// Place the particle where it would have got to by this age under gravity alone.  Ignoring drag makes this an
		// overestimate of the distance travelled, which only matters for the first lifetime: after that every particle
		// has been through the shader's integration.
		Vec4f pos = spawn_pos + vel * age + settings.accel_ws * (0.5f * age * age);
		if(wrap)
			pos = settings.emitter_pos_ws + wrapIntoBox(pos - settings.emitter_pos_ws, wrap_width, inv_wrap_width); // pos - emitter_pos_ws has w = 0.

		const float inv_total_life = 1.f / total_life;
		const bool hidden = !settings.burst && (rng.unitRandom() >= settings.emission_frac) && (settings.emission_frac < 1);
		const float stored_age_frac = hidden ? (age_frac + 2.f) : age_frac;
		const uint32 rng_state = rng.nextUInt();

		std::memcpy(p + pos_offset_B,            pos.x,           sizeof(float) * 3);
		std::memcpy(p + age_frac_offset_B,       &stored_age_frac, sizeof(float));
		std::memcpy(p + vel_offset_B,            vel.x,           sizeof(float) * 3);
		std::memcpy(p + inv_total_life_offset_B, &inv_total_life, sizeof(float));
		std::memcpy(p + rng_state_offset_B,      &rng_state,      sizeof(uint32));
	}
}


// The vertex layout the simulation pass reads: every state field, one particle per vertex.
static VertexSpec makeUpdateVertexSpec()
{
	VertexSpec spec;
	spec.attributes.resize(5);

	for(size_t i=0; i<spec.attributes.size(); ++i)
	{
		spec.attributes[i].enabled = true;
		spec.attributes[i].type = GL_FLOAT;
		spec.attributes[i].normalised = false;
		spec.attributes[i].stride = particle_stride_B;
	}

	spec.attributes[update_position_loc].num_comps = 3;
	spec.attributes[update_position_loc].offset = pos_offset_B;

	spec.attributes[update_age_frac_loc].num_comps = 1;
	spec.attributes[update_age_frac_loc].offset = age_frac_offset_B;

	spec.attributes[update_velocity_loc].num_comps = 3;
	spec.attributes[update_velocity_loc].offset = vel_offset_B;

	spec.attributes[update_inv_total_life_loc].num_comps = 1;
	spec.attributes[update_inv_total_life_loc].offset = inv_total_life_offset_B;

	spec.attributes[update_rng_state_loc].num_comps = 1;
	spec.attributes[update_rng_state_loc].type = GL_UNSIGNED_INT;
	spec.attributes[update_rng_state_loc].integer_attribute = true; // Must not be converted to float: it's a bit pattern, and floats can't hold all 32 bits of it.
	spec.attributes[update_rng_state_loc].offset = rng_state_offset_B;

	spec.checkValid();
	return spec;
}


// The vertex layout the draw pass reads: the quad corner per vertex, and the two state fields a billboard needs per
// instance.
static VertexSpec makeRenderVertexSpec(const VBORef& state_vbo)
{
	VertexSpec spec;
	spec.attributes.resize(3);

	for(size_t i=0; i<spec.attributes.size(); ++i)
	{
		spec.attributes[i].enabled = true;
		spec.attributes[i].type = GL_FLOAT;
		spec.attributes[i].normalised = false;
	}

	spec.attributes[draw_corner_loc].num_comps = 2;
	spec.attributes[draw_corner_loc].stride = sizeof(float) * 2;
	spec.attributes[draw_corner_loc].offset = 0;
	// Left with a null vbo, so it comes from the VAO's main vertex buffer, which is the shared quad VBO.

	spec.attributes[draw_particle_pos_loc].num_comps = 3;
	spec.attributes[draw_particle_pos_loc].stride = particle_stride_B;
	spec.attributes[draw_particle_pos_loc].offset = pos_offset_B;
	spec.attributes[draw_particle_pos_loc].instancing = true;
	spec.attributes[draw_particle_pos_loc].vbo = state_vbo;

	spec.attributes[draw_particle_age_frac_loc].num_comps = 1;
	spec.attributes[draw_particle_age_frac_loc].stride = particle_stride_B;
	spec.attributes[draw_particle_age_frac_loc].offset = age_frac_offset_B;
	spec.attributes[draw_particle_age_frac_loc].instancing = true;
	spec.attributes[draw_particle_age_frac_loc].vbo = state_vbo;

	spec.checkValid();
	return spec;
}


ParticleEmitterRef ParticleRenderer::addEmitter(const ParticleEmitterSettings& settings)
{
	if(settings.num_particles <= 0)
		throw glare::Exception("ParticleRenderer::addEmitter(): num_particles must be positive.");

	// No OpenGL calls here: the emitter's buffers and VAOs are built by the next think(), see buildEmitterGLData().
	ParticleEmitterRef emitter = new ParticleEmitter();
	emitter->settings = settings;
	emitter->num_particles = settings.num_particles;

	emitters.insert(emitter);

	return emitter;
}


// Builds the emitter's state buffers, seeded with its initial particles, and the VAOs that read them.  Called from
// think(), where the engine's GL context is current.
void ParticleRenderer::buildEmitterGLData(ParticleEmitter& emitter)
{
	js::Vector<uint8, 16> initial_state;
	makeInitialParticleState(emitter.settings, initial_state);

	const VertexSpec update_spec = makeUpdateVertexSpec();

	for(int i=0; i<2; ++i)
	{
		// GL_DYNAMIC_COPY: written by the GPU (transform feedback), read by the GPU (as vertex data), every frame.
		// Both buffers get the initial state, so that the very first draw has something sensible in it whichever way
		// the first simulation pass happened to flip - and so neither buffer is ever read while uninitialised.
		emitter.state_vbo[i] = new VBO(initial_state.data(), initial_state.dataSizeBytes(), GL_ARRAY_BUFFER, GL_DYNAMIC_COPY);

		// No index buffer on either VAO: the simulation pass draws points with glDrawArrays() and the draw pass draws a
		// triangle strip with glDrawArraysInstanced().
		emitter.update_vao[i] = new VAO(emitter.state_vbo[i], /*vert_indices_buf=*/NULL, update_spec);
	}

	// Built in a second pass, since a render VAO refers to the quad VBO and to one state VBO, which both exist by now.
	for(int i=0; i<2; ++i)
		emitter.render_vao[i] = new VAO(quad_vbo, /*vert_indices_buf=*/NULL, makeRenderVertexSpec(emitter.state_vbo[i]));
}


bool ParticleRenderer::updateEmitter(ParticleEmitter& emitter, const ParticleEmitterSettings& settings)
{
	if(emitter.removed)
		return false;

	// num_particles is deliberately not applied: the state buffers and their VAOs were sized for the pool the emitter
	// was built with, and resizing them would mean rebuilding all four VAOs and throwing away the live particles.
	emitter.settings = settings;
	emitter.settings.num_particles = emitter.num_particles;

	return true;
}


bool ParticleRenderer::removeEmitter(const ParticleEmitterRef& emitter)
{
	if(emitter.isNull() || emitter->removed)
		return false;

	emitter->removed = true;
	emitters_to_destroy.push_back(emitter); // Its GL objects are deleted by the next think(), where the GL context is current.
	emitters.erase(emitter);

	return true;
}


void ParticleRenderer::finishEmitter(const ParticleEmitterRef& emitter)
{
	if(emitter.isNull() || emitter->removed || emitter->settings.burst) // Bursts finish by themselves.
		return;

	if(!emitter->isGLDataBuilt()) // If it hasn't got any particles yet:
	{
		removeEmitter(emitter);
		return;
	}

	// Treat it as a burst from now on: its particles aren't respawned, and think() removes it after max_life, when they have all died.
	emitter->settings.burst = true;
	emitter->simulated_time = 0;
}


void ParticleRenderer::removeAllEmitters()
{
	for(size_t i=0; i<emitters.vector.size(); ++i)
	{
		emitters.vector[i]->removed = true;
		emitters_to_destroy.push_back(emitters.vector[i]); // Their GL objects are deleted by the next think(), where the GL context is current.
	}
	emitters.clear();
}


uint64 ParticleRenderer::numParticles() const
{
	uint64 num = 0;
	for(size_t i=0; i<emitters.vector.size(); ++i)
		num += (uint64)emitters.vector[i]->num_particles;
	return num;
}


std::string ParticleRenderer::getDiagnostics() const
{
	if(emitters.empty())
		return std::string();

	const uint64 num_particles = numParticles();
	const uint64 gpu_mem_B = num_particles * particle_stride_B * 2; // Two state buffers per emitter.

	return "Particles: " + toString(num_particles) + " in " + toString(emitters.size()) + " emitter(s), " +
		getNiceByteSize(gpu_mem_B) + " GPU\n";
}


void ParticleRenderer::think()
{
	// Delete the GL objects of emitters removed since the last think().
	emitters_to_destroy.clear();

	if(emitters.empty())
		return;

	// Build shaders and the GL data of emitters added since the last think().  Done here rather than in addEmitter(),
	// since addEmitter() may be called when the engine's GL context is not current, e.g. from a script event handler.
	buildShadersIfNeeded();
	for(size_t i=0; i<emitters.vector.size(); ++i)
		if(!emitters.vector[i]->isGLDataBuilt())
			buildEmitterGLData(*emitters.vector[i]);

	const float cur_time = opengl_engine->getCurrentTime();

	// The first think() has no previous time to difference against, and the app may well start its clock well before
	// the first frame, so it just establishes the baseline rather than taking a step of unknown length.
	if(last_think_time < 0)
	{
		last_think_time = cur_time;
		return;
	}

	const float dt = myClamp(cur_time - last_think_time, 0.f, max_timestep); // Clamped low as well: setCurrentTime() is the app's to set, and may go backwards.
	last_think_time = cur_time;

	if(dt == 0)
		return;

	if(!getUniformLocationsIfNeeded()) // Still compiling.
		return;

	ZoneScopedN("Particle simulation"); // Tracy profiler

	// Nothing is drawn: the vertex shader's only job is to produce the captured output.
	glEnable(GL_RASTERIZER_DISCARD);

	update_prog->useProgram();
	glUniform1f(update_locs.timestep, dt);

	for(size_t i=0; i<emitters.vector.size(); ++i)
	{
		ParticleEmitter& emitter = *emitters.vector[i];
		const ParticleEmitterSettings& settings = emitter.settings;

		glUniform3fv(update_locs.emitter_pos_ws, 1, settings.emitter_pos_ws.x);
		glUniform1f (update_locs.emit_radius,       settings.emit_radius);
		glUniform3fv(update_locs.emit_half_axis_ws, 1, settings.emit_half_axis_ws.x);
		glUniform1f (update_locs.emission_frac,     settings.emission_frac);
		const bool wrap = settings.wrap && (settings.emit_radius > 0); // A zero-width cube has no inverse width.
		glUniform1i (update_locs.wrap,              wrap ? 1 : 0);
		glUniform1f (update_locs.inv_wrap_width,    wrap ? (1 / (2 * settings.emit_radius)) : 0.f);
		glUniform3fv(update_locs.initial_vel_ws, 1, settings.initial_vel_ws.x);
		glUniform1f (update_locs.vel_spread,        settings.vel_spread);
		glUniform3fv(update_locs.accel_ws,       1, settings.accel_ws.x);
		glUniform1f (update_locs.drag,              settings.drag);
		glUniform1f (update_locs.min_life,          myMax(1.0e-3f, settings.min_life)); // Clamped away from zero: the shader takes the reciprocal of the lifetime.
		glUniform1f (update_locs.max_life,          myMax(1.0e-3f, settings.max_life));
		glUniform1i (update_locs.respawn,           settings.burst ? 0 : 1);

		const int dest_state = 1 - emitter.cur_state;

		emitter.update_vao[emitter.cur_state]->bindVertexArray();
		glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, /*index=*/0, emitter.state_vbo[dest_state]->bufferName());

		glBeginTransformFeedback(GL_POINTS);
		glDrawArrays(GL_POINTS, 0, emitter.num_particles);
		glEndTransformFeedback();

		emitter.cur_state = dest_state;
		emitter.simulated_time += dt;
	}

	// Drop the feedback binding before returning.  WebGL 2 rejects any attempt to use a buffer that is still bound for
	// transform feedback as vertex data, which the draw pass and the next simulation pass are both about to do - the
	// buffers swap roles every frame.
	glBindBufferBase(GL_TRANSFORM_FEEDBACK_BUFFER, /*index=*/0, 0);

	glDisable(GL_RASTERIZER_DISCARD);

	VAO::unbind();
	OpenGLProgram::useNoPrograms();

	// Remove burst emitters whose particles have all died.  Simulated time rather than wall-clock time is what counts,
	// so that a burst added while the shaders are still compiling isn't removed before it has been shown at all.
	// erase() moves the last emitter into slot i, so i isn't advanced after one.  The GL context is current here, so the GL objects of
	// a removed burst are deleted at once, unless a caller still holds a reference to it.
	for(size_t i=0; i<emitters.vector.size(); )
	{
		ParticleEmitter& emitter = *emitters.vector[i];
		if(emitter.settings.burst && (emitter.simulated_time >= emitter.settings.max_life))
		{
			emitter.removed = true;
			const ParticleEmitterRef emitter_ref = emitters.vector[i]; // A copy: erase() overwrites this slot while still using the value.
			emitters.erase(emitter_ref);
		}
		else
			++i;
	}
}


void ParticleRenderer::drawEmitter(const ParticleEmitter& emitter)
{
	const ParticleEmitterSettings& settings = emitter.settings;

	glUniform1f (draw_locs.start_radius,          settings.start_radius);
	glUniform1f (draw_locs.end_radius,            settings.end_radius);
	glUniform4f (draw_locs.start_albedo_alpha,    settings.start_albedo.r, settings.start_albedo.g, settings.start_albedo.b, settings.start_alpha);
	glUniform4f (draw_locs.end_albedo_alpha,      settings.end_albedo.r,   settings.end_albedo.g,   settings.end_albedo.b,   settings.end_alpha);
	glUniform3f (draw_locs.start_emission,        settings.start_emission.r, settings.start_emission.g, settings.start_emission.b);
	glUniform3f (draw_locs.end_emission,          settings.end_emission.r,   settings.end_emission.g,   settings.end_emission.b);

	if(settings.texture)
		opengl_engine->bindParticleTexture(*settings.texture);
	glUniform1i (draw_locs.use_texture,           settings.texture.nonNull() ? 1 : 0);

	emitter.render_vao[emitter.cur_state]->bindVertexArray();
	glDrawArraysInstanced(GL_TRIANGLE_STRIP, /*first=*/0, /*count=*/4, emitter.num_particles);
}


void ParticleRenderer::draw(const Matrix4f& view_matrix, const Matrix4f& proj_matrix)
{
	if(emitters.empty())
		return;

	if(!getUniformLocationsIfNeeded()) // Still compiling.
		return;

	ZoneScopedN("Draw particles"); // Tracy profiler

	draw_prog->useProgram();
	glUniformMatrix4fv(draw_locs.view_matrix, 1, false, view_matrix.e);
	glUniformMatrix4fv(draw_locs.proj_matrix, 1, false, proj_matrix.e);

	// The shader writes colour premultiplied by coverage, which makes the "over" operator src + dst * (1 - src_alpha).
	// For emission-only particles, src_alpha is zero, so that is plain additive blending.
	glBlendFunc(/*source factor=*/GL_ONE, /*destination factor=*/GL_ONE_MINUS_SRC_ALPHA);

	// Emitters are drawn back-to-front, by the view-space depth of their emitter position, emission-only ones included:
	// sparks behind smoke must be drawn before it, so that the smoke's "over" dims them, and sparks in front of it after.
	// That's right for emitters whose particle clouds are separate, and can't be for ones that interpenetrate.  Particles
	// within an emitter aren't ordered - see the comment on ParticleEmitterSettings.
	sorted_emitters.resize(emitters.vector.size());
	for(size_t i=0; i<emitters.vector.size(); ++i)
	{
		const ParticleEmitter* emitter = emitters.vector[i].ptr();
		sorted_emitters[i].view_z = (view_matrix * emitter->settings.emitter_pos_ws)[2];
		sorted_emitters[i].emitter = emitter;
	}
	std::sort(sorted_emitters.begin(), sorted_emitters.end(), [](const EmitterDepth& a, const EmitterDepth& b) { return a.view_z < b.view_z; }); // Most negative z, so furthest away, first.

	for(size_t i=0; i<sorted_emitters.size(); ++i)
		if(sorted_emitters[i].emitter->isGLDataBuilt())
			drawEmitter(*sorted_emitters[i].emitter);

	VAO::unbind();
	OpenGLProgram::useNoPrograms();
}
