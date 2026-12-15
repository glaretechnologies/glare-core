/*=====================================================================
ShadowMapping.h
---------------
Copyright Glare Technologies Limited 2021 -
=====================================================================*/
#pragma once


#include "BasicOpenGLTypes.h"
#include "FrameBuffer.h"
#include "OpenGLTexture.h"
#include "../utils/RefCounted.h"
#include "../utils/Reference.h"
#include "../maths/Matrix4f.h"
class OpenGLShader;
class OpenGLEngine;


/*=====================================================================
ShadowMapping
-------------
See http://www.opengl-tutorial.org/intermediate-tutorials/tutorial-16-shadow-mapping/

For 'static' shadow maps (wider view, updated less often), objects are randomly divided into 4 sets, with each set being draw onto the depth map on different frames.
There are two copies of the static shadow map depth map - one is rendered with while the other is being drawn to, then they are swapped every N frames.
=====================================================================*/
#ifdef _WIN32
#pragma warning(push)
#pragma warning(disable:4324) // Disable 'structure was padded due to __declspec(align())' warning.
#endif

class ShadowMapping : public RefCounted
{
public:
	GLARE_ALIGNED_16_NEW_DELETE

	ShadowMapping();
	~ShadowMapping();

	void init(OpenGLEngine* opengl_engine);

	static const int NUM_DYNAMIC_DEPTH_TEXTURES = 2;
	static int numDynamicDepthTextures() { return NUM_DYNAMIC_DEPTH_TEXTURES; }
	static float getDynamicDepthTextureScaleMultiplier() { return 6.0; }

	static const int NUM_STATIC_DEPTH_TEXTURES = 3;
	static int numStaticDepthTextures() { return NUM_STATIC_DEPTH_TEXTURES; }
	static float getStaticDepthTextureScaleMultiplier() { return 6.0; }

	void bindDepthTexFrameBufferAsTarget();
	void bindStaticDepthTexFrameBufferAsTarget(int index);
	void unbindFrameBuffer();

	void setCurStaticDepthTex(int i) { cur_static_depth_tex = i; }

	// False if OpenGLEngineSettings::static_shadow_maps was false at init: static_depth_tex and static_frame_buffer are then null, and shadows end at the last dynamic cascade.
	bool haveStaticDepthTextures() const { return static_depth_tex[0].nonNull(); }

private:
	GLARE_DISABLE_COPY(ShadowMapping);
public:
	// Shadow texture matrices to be set as uniforms in shaders
	Matrix4f dynamic_tex_matrix[NUM_DYNAMIC_DEPTH_TEXTURES];
	Matrix4f static_tex_matrix[NUM_STATIC_DEPTH_TEXTURES * 2];

	// Depth bias scale for each cascade: (world size of a depth map texel) / (depth range of the cascade's ortho
	// volume), so that multiplying by tan(theta) gives the normalised depth change over one texel of the receiver
	// plane, which is what the shader biases by.  Both quantities change every frame as the ortho volumes are
	// refitted to the sun direction and view frustum, so these can't be constants in the shader.
	// Kept in step with the tex matrices above: the static ones are double buffered the same way.
	float dynamic_cascade_bias_scale[NUM_DYNAMIC_DEPTH_TEXTURES];
	float static_cascade_bias_scale[NUM_STATIC_DEPTH_TEXTURES * 2];

	int dynamic_w, dynamic_h; // Width and height of dynamic_depth_tex, in pixels.
	int static_w, static_h; // Width and height of static_depth_tex textures, in pixels.
	Reference<FrameBuffer> dynamic_frame_buffer;
	Reference<OpenGLTexture> dynamic_depth_tex;
	
	// There are 2 static depth maps: One is accumulated to over multiple frames, while the other is used for lookups.
	int cur_static_depth_tex; // 0 or 1
	Reference<FrameBuffer> static_frame_buffer[2];
	Reference<OpenGLTexture> static_depth_tex[2];

	Vec4f vol_centres[NUM_STATIC_DEPTH_TEXTURES * 2];
	float terrain_min_z[NUM_STATIC_DEPTH_TEXTURES * 2];
};

#ifdef _WIN32
#pragma warning(pop)
#endif
