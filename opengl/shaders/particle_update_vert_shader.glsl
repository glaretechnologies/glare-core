/*
Advances one particle per vertex, with the new state captured by transform feedback.  See ParticleRenderer.cpp.

The pass runs with GL_RASTERIZER_DISCARD enabled, so nothing downstream of this shader executes.

Particles are integrated in world space, so they need more precision than the mediump the engine asks for by default
on WebGL: at mediump, a particle a kilometre from the origin would be quantised to steps of about a metre.
*/
precision highp float;
precision highp int;


in vec3 position_in;
in float age_frac_in; // 0 at birth, 1 at death.  Goes from 2 to 3 over a hidden life, see emission_frac.
in vec3 velocity_in;
in float inv_total_life_in; // Reciprocal of this particle's total lifetime in s.  Per particle, since lifetimes are randomised.
in uint rng_state_in;

out vec3 out_position;
out float out_age_frac;
out vec3 out_velocity;
out float out_inv_total_life;
flat out uint out_rng_state; // GLSL ES requires integer vertex outputs to be flat.

uniform float timestep; // s
uniform vec3 emitter_pos_ws;
uniform float emit_radius; // Particles are born uniformly inside a ball of this radius around emitter_pos_ws, or the cube of this half-width if wrap is set.
uniform vec3 emit_half_axis_ws; // The ball is centred on a random point on the line segment emitter_pos_ws +- emit_half_axis_ws.  Not used if wrap is set.
uniform float emission_frac; // Fraction of lives that are visible.  The rest are spent hidden, which reduces the emission rate.
uniform int wrap; // 1 to keep particles inside the cube of half-width emit_radius around emitter_pos_ws, wrapping them around at its faces.  emit_radius > 0 if so.
uniform float inv_wrap_width; // 1 / (2 emit_radius), if wrap is set.
uniform vec3 initial_vel_ws;
uniform float vel_spread; // Standard deviation of each component of the approximately Gaussian velocity offset.
uniform vec3 accel_ws; // Gravity etc.
uniform float drag; // Fraction of speed lost per second: velocity is multiplied by exp(-drag * timestep).
uniform float min_life; // s
uniform float max_life; // s
uniform int respawn; // 1 for a continuous emitter.  0 for a burst, whose particles stay dead once their life is over.


// PCG hash.  An integer generator rather than the usual fract(sin(x) * large_number) trick, whose results differ
// between GPUs and degenerate at some inputs - which would show up here as particles that share a spawn point.
uint rngNextUInt(inout uint state)
{
	state = state * 747796405u + 2891336453u;
	uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
	return (word >> 22u) ^ word;
}


float rngNextFloat(inout uint state) // Returns a value in [0, 1).
{
	return float(rngNextUInt(state) >> 8) * (1.0 / 16777216.0); // 24 bits, which is all a float can hold exactly anyway.
}


// A point drawn uniformly from the unit ball: a uniform direction, at a radius whose cube root gives equal density per
// unit volume rather than crowding the points around the centre.
vec3 rngNextPointInUnitBall(inout uint state)
{
	float z = rngNextFloat(state) * 2.0 - 1.0;
	float phi = rngNextFloat(state) * 6.2831853;
	float radius = pow(rngNextFloat(state), 1.0 / 3.0);
	float sin_theta = sqrt(max(0.0, 1.0 - z * z));
	return vec3(sin_theta * cos(phi), sin_theta * sin(phi), z) * radius;
}


// A point drawn uniformly from the cube [-1, 1]^3.
vec3 rngNextPointInUnitCube(inout uint state)
{
	float x = rngNextFloat(state) * 2.0 - 1.0;
	float y = rngNextFloat(state) * 2.0 - 1.0;
	float z = rngNextFloat(state) * 2.0 - 1.0;
	return vec3(x, y, z);
}


// Wraps each component of v into [-width/2, width/2).
vec3 wrapIntoBox(vec3 v, float width, float inv_width)
{
	return v - floor(v * inv_width + 0.5) * width;
}


// Approximately normally distributed, with mean 0 and standard deviation 1: the sum of 4 uniform randoms (Irwin-Hall),
// centred and scaled.  Bounded to +-2 sqrt(3) (about 3.46 standard deviations), so there are no far outliers.
float rngNextApproxGaussian(inout uint state)
{
	float sum = rngNextFloat(state) + rngNextFloat(state) + rngNextFloat(state) + rngNextFloat(state);
	return (sum - 2.0) * 1.7320508; // Sum has mean 2 and variance 4/12, so scale by sqrt(3).
}


void main()
{
	uint rng_state = rng_state_in;

	vec3 pos = position_in;
	vec3 vel = velocity_in;
	float inv_total_life = inv_total_life_in;
	float age_frac = age_frac_in + timestep * inv_total_life_in;

	float life_end = (age_frac_in >= 2.0) ? 3.0 : 1.0; // age_frac at the end of the current life, which is a hidden one if age_frac_in >= 2.

	if(age_frac >= 1.0 && respawn == 0)
	{
		// Dead burst particle.  Left where it is: age_frac >= 1 is what makes the draw pass skip it.
	}
	else if(age_frac >= life_end)
	{
		// Respawn.  The particle carries its RNG stream across lives rather than being reseeded, so each particle walks
		// a different part of the sequence and successive lives don't repeat.
		pos = emitter_pos_ws + ((wrap != 0) ? rngNextPointInUnitCube(rng_state) : rngNextPointInUnitBall(rng_state)) * emit_radius;
		if(wrap == 0)
			pos += emit_half_axis_ws * (rngNextFloat(rng_state) * 2.0 - 1.0);

		vec3 vel_offset = vec3(rngNextApproxGaussian(rng_state), rngNextApproxGaussian(rng_state), rngNextApproxGaussian(rng_state));
		vel = initial_vel_ws + vel_offset * vel_spread;

		inv_total_life = 1.0 / mix(min_life, max_life, rngNextFloat(rng_state));

		// Start the new life partway through this step by however much the old one overran, so that a particle's
		// lifetime doesn't get quantised up to a whole frame and emission stays evenly spread in time.
		age_frac = (age_frac - life_end) * (inv_total_life / inv_total_life_in);

		// Spend this life hidden, with probability 1 - emission_frac.  Particles keep turning over at the same rate whether or not they are
		// visible, so their ages stay evenly spread, and a change to emission_frac changes the emission rate at once.
		if(rngNextFloat(rng_state) >= emission_frac) // rngNextFloat() < 1, so never true if emission_frac is 1.
			age_frac += 2.0; // The draw pass skips particles with age_frac >= 1.
	}
	else
	{
		// Semi-implicit Euler: the velocity is updated first and the new velocity moves the particle.  At the timesteps
		// a frame gives us that stays stable where explicit Euler gains energy.
		vel = (vel + accel_ws * timestep) * exp(-drag * timestep);
		pos += vel * timestep;

		// A particle that moved out of the cube, or that the cube moved away from, comes back in on the opposite side.
		if(wrap != 0)
			pos = emitter_pos_ws + wrapIntoBox(pos - emitter_pos_ws, 2.0 * emit_radius, inv_wrap_width);
	}

	out_position = pos;
	out_age_frac = age_frac;
	out_velocity = vel;
	out_inv_total_life = inv_total_life;
	out_rng_state = rng_state;

	gl_Position = vec4(0.0, 0.0, 0.0, 1.0); // Never rasterised, but some drivers warn about a vertex shader that leaves this unwritten.
}
