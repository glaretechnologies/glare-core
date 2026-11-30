/*
Stub fragment shader for the particle simulation pass, which runs with GL_RASTERIZER_DISCARD enabled and so never gets
here.  It exists because WebGL 2 refuses to link a program without a fragment shader, where desktop OpenGL is happy to
link a vertex-shader-only program for transform feedback.  See ParticleRenderer.cpp.
*/
precision highp float;


out vec4 colour_out;


void main()
{
	colour_out = vec4(0.0);
}
