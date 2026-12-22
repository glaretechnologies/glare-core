/*
Draws the particle state buffer as camera-facing billboards, one instance per particle.  See ParticleRenderer.cpp.

The per-instance attributes are read straight out of the buffer the simulation pass wrote, so particle positions never
make a round trip to the CPU.
*/
precision highp float;


in vec2 corner_in; // Per vertex: the quad corner, in [-1, 1]^2.

// Per instance, from the particle state buffer:
in vec3 particle_pos_in;
in float particle_age_frac_in;

out vec2 corner;
out float age_frac;
out vec3 pos_ws; // Of this corner of the billboard.
out vec3 pos_cs;

uniform mat4 view_matrix;
uniform mat4 proj_matrix;
uniform float start_radius; // World-space radius of a particle at birth.
uniform float end_radius; // ... and at death.


void main()
{
	// A dead particle of a burst emitter, which isn't respawned, or a particle that is hidden to reduce the emission rate.  Put all four corners at the same point outside the
	// clip volume, so the quad is degenerate and clipped away.
	if(particle_age_frac_in >= 1.0)
	{
		gl_Position = vec4(2.0, 2.0, 2.0, 1.0);
		corner = corner_in;
		age_frac = 1.0;
		pos_ws = particle_pos_in;
		pos_cs = vec3(0.0);
		return;
	}

	// Billboard in camera space: offsetting the transformed centre along camera x and y faces the quad at the camera
	// without needing the camera basis vectors, and keeps the particle a fixed world-space size.
	vec4 corner_cs = view_matrix * vec4(particle_pos_in, 1.0);
	float radius = mix(start_radius, end_radius, particle_age_frac_in);
	vec2 offset_cs = corner_in * radius;
	corner_cs.xy += offset_cs;

	gl_Position = proj_matrix * corner_cs;

	corner = corner_in;
	age_frac = particle_age_frac_in;
	pos_cs = corner_cs.xyz;
	// The same offset in world space: camera x and y are the first two rows of the view matrix's rotation, as it is orthonormal.
	pos_ws = particle_pos_in + offset_cs.x * vec3(view_matrix[0][0], view_matrix[1][0], view_matrix[2][0]) + offset_cs.y * vec3(view_matrix[0][1], view_matrix[1][1], view_matrix[2][1]);
}
