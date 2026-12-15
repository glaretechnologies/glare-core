/*=====================================================================
OpenGLProgram.cpp
----------------
Copyright Glare Technologies Limited 2023 -
=====================================================================*/
#include "OpenGLProgram.h"


#include "IncludeOpenGL.h"
#include "OpenGLShader.h"
#include "../utils/Exception.h"
#include "../utils/ConPrint.h"
#include "../utils/StringUtils.h"
#include "../utils/Timer.h"
#include <tracy/Tracy.hpp>


#define GL_COMPLETION_STATUS_KHR			0x91B1


static const std::string getLog(GLuint program)
{
	// Get log length including null terminator
	GLint log_length = 0;
	glGetProgramiv(program, GL_INFO_LOG_LENGTH, &log_length);
		
	std::string log;
	if(log_length > 0)
	{
		log.resize(log_length - 1);
		if(log_length >= 1)
			glGetProgramInfoLog(program, log_length, NULL, &log[0]);
	}
	return log;
}


UniformLocations::UniformLocations() 
:	caustic_tex_location(-1), snow_ice_normal_map_location(-1)
{}


OpenGLProgram::OpenGLProgram(const std::string& prog_name_, const Reference<OpenGLShader>& vert_shader_, const Reference<OpenGLShader>& frag_shader_, uint32 program_index_, bool wait_for_build_to_complete,
	const OpenGLProgramExtraArgs& extra_args)
:	program(0),
	prog_name(prog_name_),
	per_ob_data_index_loc(-1),
	model_matrix_loc(-1),
	view_matrix_loc(-1),
	proj_matrix_loc(-1),
	normal_matrix_loc(-1),
	joint_matrix_loc(-1),
	time_loc(-1),
	colour_loc(-1),
	albedo_texture_loc(-1),
	campos_os_loc(-1),
	ob_random_num_loc(-1),
	uses_phong_uniforms(false),
	is_depth_draw(false),
	depth_draw_samples_diffuse_tex(false),
	depth_draw_reads_depth_uniforms(true),
	is_outline(false),
	uses_vert_uniform_buf_obs(false),
	program_index(program_index_),
	supports_gpu_resident(false),
	uses_skinning(false),
	built_successfully(false),
	shaders_finished_compiling(false),
	started_linking(false)
{
	ZoneScoped; // Tracy profiler
	ZoneText(prog_name_.c_str(), prog_name_.size());

	// conPrint("Creating OpenGLProgram " + prog_name_ + "...");
	build_start_time = Clock::getCurTimeRealSec();

	vert_shader = vert_shader_;
	frag_shader = frag_shader_;

	{
		ZoneScopedN("glCreateProgram");
		program = glCreateProgram();
		if(program == 0)
			throw glare::Exception("Failed to create OpenGL program '" + prog_name + "'.");
	}

	if(vert_shader) glAttachShader(program, vert_shader->shader);
	if(frag_shader) glAttachShader(program, frag_shader->shader);


	{
		ZoneScopedN("Bind shader input variables");

		// Bind shader input variables.
		// This corresponds to the order we supply vertex attributes in our mesh VAOs.
		// This needs to go before glLinkProgram()
		glBindAttribLocation(program, 0, "position_in");
		glBindAttribLocation(program, 1, "normal_in");
		glBindAttribLocation(program, 1, "imposter_width_in");
		glBindAttribLocation(program, 2, "texture_coords_0_in");
		glBindAttribLocation(program, 3, "vert_colours_in");
		glBindAttribLocation(program, 3, "imposter_rot_in");
		glBindAttribLocation(program, 4, "lightmap_coords_in");
		glBindAttribLocation(program, 5, "instance_matrix_in"); // uses attribute indices 5, 6, 7, 8
		//glBindAttribLocation(program, 9, "instance_colour_in");
		glBindAttribLocation(program, 9, "joint");
		glBindAttribLocation(program, 10, "weight");
		glBindAttribLocation(program, 11, "tangent_in");
		glBindAttribLocation(program, 12, "combined_mat_index_in");

		for(size_t i=0; i<extra_args.input_vert_attribute_bindings.size(); ++i)
			glBindAttribLocation(program, extra_args.input_vert_attribute_bindings[i].index, extra_args.input_vert_attribute_bindings[i].name.c_str());
	}

	// Declare the transform feedback captures.  Like the attribute bindings above this has to go before glLinkProgram(),
	// since the linker decides the layout of the captured data and stops the captured outputs being optimised away.
	if(!extra_args.transform_feedback_varyings.empty())
	{
		std::vector<const char*> varying_names(extra_args.transform_feedback_varyings.size());
		for(size_t i=0; i<extra_args.transform_feedback_varyings.size(); ++i)
			varying_names[i] = extra_args.transform_feedback_varyings[i].c_str();

		glTransformFeedbackVaryings(program, (GLsizei)varying_names.size(), varying_names.data(), GL_INTERLEAVED_ATTRIBS);
	}

	// conPrint("Start of OpenGL program '" + prog_name + "' build took " + doubleToStringNDecimalPlaces(Clock::getCurTimeRealSec() - build_start_time, 4) + " s");

	if(wait_for_build_to_complete)
	{
		glLinkProgram(program);
		started_linking = true;

		forceFinishLinkAndDoPostLinkCode();

		// conPrint("================== Blocking build of OpenGL program '" + prog_name + "' took " + doubleToStringNDecimalPlaces(Clock::getCurTimeRealSec() - build_start_time, 4) + " s ==================");
		
		built_successfully = true;
	}
}


OpenGLProgram::~OpenGLProgram()
{
	glDeleteProgram(program);
}


void OpenGLProgram::forceFinishLinkAndDoPostLinkCode()
{
	ZoneScoped; // Tracy profiler

	if(built_successfully) // If already done, don't do again
		return;

	if(!started_linking)
	{
		glLinkProgram(program);
		started_linking = true;
	}

	// Get link status.  This should force the compilation and linking to complete, if it hasn't already.
	GLint program_ok;
	glGetProgramiv(program, GL_LINK_STATUS, &program_ok);

	// AMD drivers don't print anything useful in the program link log, we need to print out the log from the shaders as well.
	std::string combined_log;
	if(vert_shader)
	{
		const std::string log = vert_shader->getLog();
		if(!isAllWhitespace(log))
		{
			combined_log += vert_shader->path + ": \n" + log;
			conPrint(vert_shader->path + ": \n" + log);
		}
	}
	if(frag_shader)
	{
		const std::string log = frag_shader->getLog();
		if(!isAllWhitespace(log))
		{
			combined_log += frag_shader->path + ": \n" + log;
			conPrint(frag_shader->path + ": \n" + log);
		}
	}

	const std::string program_log = getLog(program);
	if(!isAllWhitespace(program_log))
	{
		combined_log += program_log;
		conPrint("shader program '" + prog_name + "' log:\n" + program_log);
	}

	if(!program_ok)
	{
#if EMSCRIPTEN
		// Print the full source of shaders with a non-empty log, so that driver-specific compile failures on devices we
		// can only reach via remote debugging can be reproduced.
		if(vert_shader && !isAllWhitespace(vert_shader->getLog()))
			conPrint("Source of " + vert_shader->path + ":\n" + vert_shader->getSource());
		if(frag_shader && !isAllWhitespace(frag_shader->getLog()))
			conPrint("Source of " + frag_shader->path + ":\n" + frag_shader->getSource());
#endif
		throw glare::Exception("Failed to link shader program '" + prog_name + "': " + combined_log);
	}

	model_matrix_loc   = glGetUniformLocation(program, "model_matrix");
	view_matrix_loc    = glGetUniformLocation(program, "view_matrix");
	proj_matrix_loc    = glGetUniformLocation(program, "proj_matrix");
	normal_matrix_loc  = glGetUniformLocation(program, "normal_matrix");
	joint_matrix_loc   = glGetUniformLocation(program, "joint_matrix");
					   
	time_loc           = glGetUniformLocation(program, "time");
	colour_loc         = glGetUniformLocation(program, "colour");
	albedo_texture_loc = glGetUniformLocation(program, "albedo_texture");
	campos_os_loc      = glGetUniformLocation(program, "campos_os");
	ob_random_num_loc  = glGetUniformLocation(program, "ob_random_num");

	// Get locations of user uniforms
	for(size_t i=0; i<user_uniform_info.size(); ++i)
		user_uniform_info[i].loc = glGetUniformLocation(program, user_uniform_info[i].name.c_str());

	built_successfully = true;
}


bool OpenGLProgram::checkLinkingDone()
{
	ZoneScoped; // Tracy profiler

	//if((Clock::getCurTimeRealSec() - build_start_time) < 10.0) return; // TEMP DEBUG simulate long build time

	if(!shaders_finished_compiling)
	{
		// Poll the shaders to see if they have compiled
		if(vert_shader && !vert_shader->checkCompilingDone())
			return false;

		if(frag_shader && !frag_shader->checkCompilingDone())
			return false;

		// Start linking:
		if(!started_linking)
		{
			ZoneScopedN("glLinkProgram");
			glLinkProgram(program);
			started_linking = true;
		}

		shaders_finished_compiling = true;
		return false; // Need to return false otherwise AMD drivers will block while querying GL_COMPLETION_STATUS_KHR below.
	}

	// If the shaders have built, see if the linking has done:
	{
		ZoneScopedN("program GL_COMPLETION_STATUS_KHR query");

		GLint linking_done_val = 0;
		glGetProgramiv(program, GL_COMPLETION_STATUS_KHR, &linking_done_val);
		return linking_done_val != 0;
	}
}


std::string OpenGLProgram::getProgramBinary()
{
	GLint binary_length = 0;
	glGetProgramiv(program, GL_PROGRAM_BINARY_LENGTH, &binary_length);

	GLsizei length = 0;
	GLenum binary_format = 0;
	std::string binary(binary_length, '\0');
	glGetProgramBinary(program, /*bufsize=*/(GLsizei)binary.size(), /*length=*/&length, &binary_format, /*binary=*/binary.data());

	binary.resize(length);
	return binary;
}


void OpenGLProgram::useProgram() const
{
	glUseProgram(program);
}


void OpenGLProgram::useNoPrograms()
{
	glUseProgram(0);
}


void OpenGLProgram::bindAttributeLocation(int index, const std::string& name)
{
	glBindAttribLocation(program, index, name.c_str());
}


int OpenGLProgram::getUniformLocation(const std::string& name)
{
	const int res = glGetUniformLocation(program, name.c_str());
#ifndef NDEBUG
	//if(res < 0)
	//	conPrint("Warning: for program '" + prog_name + "': failed to get uniform '" + name + "'.");
#endif
	return res;
}


int OpenGLProgram::getAttributeLocation(const std::string& name)
{
	const GLint res = glGetAttribLocation(program, name.c_str());
	return res;
}


void OpenGLProgram::appendUserUniformInfo(UserUniformInfo::UniformType uniform_type, const std::string& name)
{
	const int index = (int)user_uniform_info.size();

	const int uniform_location = built_successfully ? getUniformLocation(name) : -1;
	
	user_uniform_info.push_back(UserUniformInfo(
		uniform_location, // location
		index, // index in user_uniform_info
		uniform_type
	));
	if(!built_successfully)
		user_uniform_info.back().name = name;
}
