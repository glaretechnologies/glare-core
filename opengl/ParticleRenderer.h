/*=====================================================================
ParticleRenderer.h
------------------
Copyright Glare Technologies Limited 2026 -
=====================================================================*/
#pragma once


#include "../graphics/colour3.h"
#include "../maths/Vec4f.h"
#include "../utils/LinearIterSet.h"
#include "../utils/MemAlloc.h"
#include "../utils/Platform.h"
#include "../utils/RefCounted.h"
#include "../utils/Reference.h"
#include <string>
#include <vector>


class Matrix4f;
class OpenGLEngine;
class OpenGLProgram;
class OpenGLTexture;
class VBO;
class VAO;


/*=====================================================================
ParticleEmitterSettings
-----------------------
Describes one emitter.  Every particle it owns is respawned from these values when its life runs out, so changing them
with ParticleRenderer::updateEmitter() takes effect gradually, as particles turn over, rather than all at once.
=====================================================================*/
struct ParticleEmitterSettings
{
	GLARE_ALIGNED_16_NEW_DELETE // Holds Vec4fs, which need 16-byte alignment.

	ParticleEmitterSettings();
	~ParticleEmitterSettings();
	ParticleEmitterSettings(const ParticleEmitterSettings& other);
	ParticleEmitterSettings& operator = (const ParticleEmitterSettings& other);

	int num_particles; // The pool is fixed: a particle that dies is immediately reborn, so this is both the pool size and the number drawn.

	Vec4f emitter_pos_ws; // Particles are born uniformly inside a ball of radius emit_radius around this point, or a cube if wrap is set.
	float emit_radius;

	// If non-zero, the ball that a particle is born in is centred on a random point on the line segment from emitter_pos_ws - emit_half_axis_ws
	// to emitter_pos_ws + emit_half_axis_ws.  Zero by default.  Not used if wrap is set.
	Vec4f emit_half_axis_ws;

	// In [0, 1].  Scales the emission rate, which is emission_frac * num_particles / (mean life).  1 by default.
	// Unlike the other settings, changing this has an immediate effect on the number of particles emitted.  Particles that are already
	// alive are not affected, so it can be set to 0 to stop emitting without making them vanish.  Not used for bursts.
	float emission_frac;

	// If true, particles are born uniformly inside the cube of half-width emit_radius around emitter_pos_ws, and stay in it: a particle
	// that leaves through one face comes back in through the opposite one.  For precipitation, which moves the emitter with the
	// camera, so that the camera is always surrounded by particles however fast it moves.
	bool wrap;

	Vec4f initial_vel_ws; // m/s.  Each particle gets an approximately Gaussian random offset, with standard deviation vel_spread per component.
	float vel_spread;

	Vec4f accel_ws; // m/s^2.  Gravity, wind, etc.
	float drag; // Fraction of speed lost per second: velocity is multiplied by exp(-drag * dt).

	float min_life, max_life; // s.  Each particle's lifetime is drawn uniformly from this range.

	float start_radius, end_radius; // World-space radius of a particle at birth and at death.

	// The particle's material at birth and at death, interpolated over its life.  These follow OpenGLMaterial.
	//
	// albedo is linear sRGB, lit by the sun (with shadows) and the sky.  alpha is the opacity of that lit part.
	// emission is linear sRGB spectral radiance * 1.0e-9, in the same units as OpenGLMaterial
	// emission_linear_rgb * emission_scale.  It is added whatever the opacity.
	//
	// A particle with zero alpha only adds light - sparks, fire, magic - and since adding is commutative these never
	// need ordering among themselves.  Particles with non-zero alpha occlude what's behind them, like snow or smoke,
	// including emission-only particles, so strictly everything needs drawing back-to-front.  Emitters are, ordered by
	// the depth of emitter_pos_ws, but the particles within an emitter aren't: they're drawn in the order the buffer
	// happens to hold them.  That's invisible while the particles are small or faint, and shows up as flickering where
	// large, opaque ones overlap.
	Colour3f start_albedo, end_albedo;
	float start_alpha, end_alpha;
	Colour3f start_emission, end_emission;

	// If non-null, each particle is drawn as this texture on its billboard, instead of as a soft round blob.  The texture's alpha
	// is the particle's coverage, and its RGB multiplies both the albedo and the emission.
	Reference<OpenGLTexture> texture;

	// False for a continuous emitter, whose particles respawn when they die, and which starts up already running, with
	// its particles spread through their lives.
	//
	// True for a one-shot burst, such as a firework explosion: every particle is born at once at the start, at age 0, and
	// isn't respawned when it dies.  ParticleRenderer removes a burst emitter by itself once max_life has been simulated,
	// at which point every particle is dead, and sets its removed flag.
	bool burst;
};


/*=====================================================================
ParticleEmitter
---------------
One registered emitter: its settings, and its GPU state, which is two state buffers that take turns being the
simulation's source and destination, plus the VAOs that read them in each of the two roles.  See the ping-ponging
comment on ParticleRenderer.

Returned by ParticleRenderer::addEmitter().  Callers should only read settings and removed, and change the settings
with ParticleRenderer::updateEmitter(); the other members belong to ParticleRenderer.
=====================================================================*/
class ParticleEmitter : public RefCounted
{
public:
	GLARE_ALIGNED_16_NEW_DELETE // settings holds Vec4fs, which need 16-byte alignment.

	ParticleEmitter();
	~ParticleEmitter(); // Out of line, as VBO and VAO are only forward-declared here.

	ParticleEmitterSettings settings;

	// Set once the emitter has been removed from the renderer, by ParticleRenderer::removeEmitter() or removeAllEmitters(), or by
	// the renderer itself for a finished burst.  A removed emitter is no longer simulated or drawn, and updateEmitter() ignores it.
	bool removed;

	//---------------------- Used by ParticleRenderer only ----------------------
	int num_particles; // The pool size the state buffers were built with.

	// Null until the first think() after the emitter was added, which is when they are built - see ParticleRenderer::addEmitter().
	Reference<VBO> state_vbo[2];
	Reference<VAO> update_vao[2]; // update_vao[i] reads state_vbo[i] as per-vertex attributes, for the simulation pass.
	Reference<VAO> render_vao[2]; // render_vao[i] reads state_vbo[i] as per-instance attributes, alongside the shared quad VBO.

	bool isGLDataBuilt() const { return state_vbo[0].nonNull(); }

	int cur_state; // Index of the buffer holding the current state.  The simulation captures into the other one, then flips this.

	float simulated_time; // Total timestep simulated so far, in s, or since finishEmitter() was called.  A burst emitter is removed once this reaches its max_life.

private:
	GLARE_DISABLE_COPY(ParticleEmitter);
};
typedef Reference<ParticleEmitter> ParticleEmitterRef;


struct ParticleEmitterRefHash
{
	size_t operator() (const ParticleEmitterRef& emitter) const
	{
		return (size_t)emitter.ptr() >> 3; // Assuming 8-byte aligned, get rid of lower zero bits.
	}
};


/*=====================================================================
ParticleRenderer
----------------
A simple GPU particle system.  Owned by OpenGLEngine - get at it with OpenGLEngine::getParticleRenderer().  Callers
register an emitter with addEmitter() and keep the returned ParticleEmitterRef to later change or remove it.

Particle state lives only on the GPU.  Each frame the simulation pass runs the emitter's particles through
particle_update_vert_shader.glsl and captures the results with transform feedback; the draw pass then reads that same
buffer as per-instance vertex attributes and expands each particle into a camera-facing quad.  Nothing is read back,
and the CPU cost per emitter per frame is a handful of uniform sets and two draw calls.

Why transform feedback
----------------------
Compute shaders and SSBOs would be the obvious way to write particle state from the GPU, and neither exists in WebGL 2
(OpenGL ES 3.0), which the engine also targets.  Transform feedback does exist there, and is the only GPU-side buffer
write available, so it is what both backends use rather than maintaining two paths.

Its constraint is that a shader invocation can only write its own output: there is no scatter, so particles can't be
appended to a list or spawned by anything but themselves.  Hence the fixed pool - a particle whose age reaches its
lifetime respawns itself from the emitter settings in the same pass, which needs no cross-invocation communication.
The maximum emission rate is therefore num_particles / mean_life.  It can be reduced with
ParticleEmitterSettings::emission_frac, which makes particles spend some of their lives hidden.

Ping-ponging
------------
A buffer can't be captured into and read from in the same pass, so each emitter holds two state buffers and alternates
which is the source: pass N reads buffer A and captures into B, pass N+1 the other way around.  Each buffer gets a VAO
of its own for both roles, since the vertex layouts differ (the simulation reads all five fields per vertex, the draw
pass reads two of them per instance).  So four VAOs per emitter, built once, in the first think() after addEmitter().

The particles are drawn with premultiplied "over" blending and no depth write.  Emitters are sorted back-to-front by
emitter position, but individual particles aren't - sorting those would be the one thing to force
per-frame CPU work proportional to the particle count, or a GPU sort.  Emission-only particles don't need it; see
ParticleEmitterSettings for what it costs occluding ones.  They do depth-test against the scene, so geometry occludes
them.

Particles are lit by the sun and sky, with the sun shadowed by the engine's shadow maps and cloud shadows, and fogged
like other geometry.  So the draw program is built by the engine - see OpenGLEngine::buildParticleDrawProgram().

Not handled:
 - sorting of occluding particles within an emitter, or between emitters whose particles interpenetrate.
 - collision with the scene, or lighting from local lights.
 - animated particles, or particles rotated individually: a textured particle is drawn upright on its billboard.
 - varying num_particles on an existing emitter - updateEmitter() keeps the pool it was built with.
=====================================================================*/
class ParticleRenderer
{
public:
	// Doesn't touch OpenGL: the buffers and the shader programs are built by the first think() with an emitter
	// registered, so an engine that never draws a particle doesn't pay for them.
	ParticleRenderer(OpenGLEngine& opengl_engine);
	~ParticleRenderer();

	// Registers an emitter.  Makes no OpenGL calls, so can be called when the engine's GL context isn't current: the
	// emitter's state buffers are allocated and seeded with its initial particles by the next think(), so it is first
	// drawn in the frame after this call.  A continuous emitter's initial particles are at random points in their lives, so
	// that it starts up already running rather than emitting its first full batch in one go.
	//
	// Throws glare::Exception if settings.num_particles is not positive.
	ParticleEmitterRef addEmitter(const ParticleEmitterSettings& settings);

	// Applies new settings to an emitter.  num_particles is ignored: the pool keeps the size it was built with.
	// Does nothing and returns false if the emitter has been removed.
	bool updateEmitter(ParticleEmitter& emitter, const ParticleEmitterSettings& settings);

	// Remove emitters, and set their removed flags.  Like addEmitter(), these make no OpenGL calls: the emitters stop being drawn
	// at once, and their GL objects are deleted by the next think(), unless a caller still holds a reference, in which case
	// they are deleted when the last reference is dropped.
	bool removeEmitter(const ParticleEmitterRef& emitter); // Returns false if the emitter had already been removed.

	// Stops a continuous emitter from emitting, and removes it once the particles that are already alive have died.  The emitter should not be
	// updated after this.  Callers can drop their reference straight away.  Does nothing if emitter is null or has been removed.
	void finishEmitter(const ParticleEmitterRef& emitter);
	void removeAllEmitters();

	size_t numEmitters() const { return emitters.size(); }
	uint64 numParticles() const; // Total over all emitters.

	// Single-line summary of the emitters and their GPU memory use, for the diagnostics display.  Returns an empty
	// string if no emitter is registered.
	std::string getDiagnostics() const;

	// Advances every emitter, with one transform feedback pass each.  Called by OpenGLEngine::draw() before any
	// drawing, so that the state the draw pass reads is this frame's.  The timestep comes from the engine's current
	// time, and is clamped: a long stall shouldn't teleport every particle.
	// Also removes burst emitters whose particles have all died.
	void think();

	// Draws every emitter's particles.  Expects blending, the depth test and the target framebuffer to be set up by the
	// caller - see OpenGLEngine::drawParticles().
	void draw(const Matrix4f& view_matrix, const Matrix4f& proj_matrix);

	// Null until the first think() with an emitter registered, and not built for a frame or two after that if the driver compiles shaders in
	// parallel, so OpenGLEngine checks both before running either pass.
	const Reference<OpenGLProgram>& getUpdateProgram() const { return update_prog; }
	const Reference<OpenGLProgram>& getDrawProgram()   const { return draw_prog; }

private:
	GLARE_DISABLE_COPY(ParticleRenderer);

	void buildShadersIfNeeded();
	void buildEmitterGLData(ParticleEmitter& emitter);
	void drawEmitter(const ParticleEmitter& emitter); // Sets the emitter's uniforms and draws its particles.  Expects draw_prog to be in use.
	bool getUniformLocationsIfNeeded(); // Returns true once both programs are built and their uniform locations cached.

	Reference<OpenGLProgram> update_prog; // The transform feedback simulation program.  Shared by every emitter.
	Reference<OpenGLProgram> draw_prog; // The billboard program.  Shared by every emitter.

	// Uniform locations, looked up once both programs have finished linking - which, with parallel shader compilation,
	// is later than when they were created.
	struct UpdateProgLocs
	{
		int timestep, emitter_pos_ws, emit_radius, emit_half_axis_ws, emission_frac, wrap, inv_wrap_width, initial_vel_ws, vel_spread, accel_ws, drag, min_life, max_life, respawn;
	};
	struct DrawProgLocs
	{
		int view_matrix, proj_matrix, start_radius, end_radius, start_albedo_alpha, end_albedo_alpha, start_emission, end_emission, use_texture;
	};
	UpdateProgLocs update_locs;
	DrawProgLocs draw_locs;
	bool uniform_locs_valid;

	float last_think_time; // Engine time think() last ran at, which the timestep is the difference from.  Negative before the first think().

	OpenGLEngine* opengl_engine;

	Reference<VBO> quad_vbo; // The 4 corners the draw pass instances.  Shared by every emitter.

	glare::LinearIterSet<ParticleEmitterRef, ParticleEmitterRefHash> emitters; // Iteration order changes when an emitter is removed.
	std::vector<ParticleEmitterRef> emitters_to_destroy; // Removed emitters, whose GL objects are deleted by the next think().

	// The emitters in back-to-front draw order, rebuilt by each draw().  A member so that it doesn't allocate every frame.
	struct EmitterDepth
	{
		float view_z; // View-space z of the emitter position.  The camera looks down -z, so more negative is further away.
		const ParticleEmitter* emitter;
	};
	std::vector<EmitterDepth> sorted_emitters;
};
