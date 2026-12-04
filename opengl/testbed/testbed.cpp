/*=====================================================================
testbed.cpp
-----------
Copyright Glare Technologies Limited 2023 -
=====================================================================*/

// For testing the OpenGL Engine
#include "ClothFlags.h"


#include <opengl/ui/GLUITextView.h>
#include <opengl/ui/GLUI.h>
#include <maths/GeometrySampling.h>
#include <graphics/FormatDecoderGLTF.h>
#include <graphics/MeshSimplification.h>
#include <graphics/PNGDecoder.h>
#include <graphics/ImageMap.h>
#include <opengl/OpenGLEngine.h>
#include <opengl/AsyncTextureLoader.h>
#include <graphics/BasisDecoder.h>
#include <opengl/GLMeshBuilding.h>
#include <indigo/TextureServer.h>
#include <opengl/MeshPrimitiveBuilding.h>
#include <opengl/CloudNoise.h>
#include <utils/TaskManager.h>
#include <utils/Exception.h>
#include <utils/StandardPrintOutput.h>
#include <utils/IncludeWindows.h>
#include <utils/PlatformUtils.h>
#include <utils/UTF8Utils.h>
#include <utils/FileUtils.h>
#include <utils/ConPrint.h>
#include <utils/StringUtils.h>
#include <utils/StackAllocator.h>
#include <GL/gl3w.h>
#include <SDL_opengl.h>
#include <SDL.h>
#include <imgui.h>
#include <backends/imgui_impl_opengl3.h>
#include <backends/imgui_impl_sdl2.h>
#include <string>
#if EMSCRIPTEN
#include <emscripten.h>
#include <emscripten/html5.h>
#endif
#include <ui/GLUILineEdit.h>


#if !defined(EMSCRIPTEN)
#define EM_BOOL bool
#endif

//static EM_BOOL doOneMainLoopIter(double time, void *userData);
static void doOneMainLoopIter();


static void setGLAttribute(SDL_GLattr attr, int value)
{
	const int result = SDL_GL_SetAttribute(attr, value);
	if(result != 0)
	{
		const char* err = SDL_GetError();
		throw glare::Exception("Failed to set OpenGL attribute: " + (err ? std::string(err) : "[Unknown]"));
	}
}


Reference<AsyncTextureLoader> async_texture_loader; // Declared before opengl_engine so it outlives it: the engine cancels its loads in its destructor.
Reference<OpenGLEngine> opengl_engine;
GLObjectRef main_test_ob;
GLObjectRef simplified_ob;
GLUIRef gl_ui;

float cam_phi = 0.0;
float cam_theta = 1.8f;
Vec4f cam_pos(0,-5,2,1);

Timer* timer;
Timer* time_since_last_frame;
Timer* stats_timer;
Timer* diagnostics_timer;
int num_frames = 0;
std::string last_diagnostics;
bool reset = false;
double fps = 0;
bool wireframes = false;

SDL_Window* win;
SDL_GLContext gl_context;

float sun_phi = 1.f;
float sun_theta = Maths::pi<float>() / 4;

StandardPrintOutput print_output;
static bool quit = false;

static bool doing_cam_rotate_mouse_drag = false;


// Offscreen capture mode, enabled with --capture <path>: draw a fixed number of warm-up frames (meshes and
// textures load asynchronously, so the first frames are not representative), then write a PNG and exit.
// The engine time is pinned to capture_time rather than taken from the wall clock, so that a given set of
// arguments always produces the same image - which is what makes captures comparable across a shader change.
// See writeScreenshot().
static std::string capture_path;
static int capture_after_num_frames = 60;
static float capture_time = 10.f;
static int total_frames_drawn = 0;

// Number of screenshots written by the F12 key this run, used to name them.
static int num_key_screenshots_written = 0;

// Overrides for OpenGLScene::cloud_settings, given as --cloud <field> <value>.  The cloud parameters are the
// ones most likely to want sweeping, and they live in a C++ struct rather than in the shader, so without this
// every value tried would cost a rebuild.
static std::vector<std::pair<std::string, float> > cloud_setting_overrides;

// --dump-cloud-noise <dir>: write slices of the cloud noise volumes there and exit, without opening a window.
static std::string dump_cloud_noise_dir;

// --dump-cloud-env <path>: write the directional cloud map used for reflections, then carry on.
static std::string dump_cloud_env_path;

// --cloud-env-pattern <n>: fill the cloud map with a test pattern instead of clouds.  See
// OpenGLEngine::cloud_env_debug_pattern.
static int cloud_env_debug_pattern = 0;

// --water: add a large flat water plane, for looking at reflections.  Off by default, so the testbed's usual
// scene is unchanged.  (The water object further down is inside an #if 0.)
static bool add_water_plane = false;
static float water_level_z = 0.5f; // --water-level <z>: height of the water plane.  The ground is at z = 0.
static bool claude_temp_shadow_test = true; // CLAUDE_TEMP_DISABLE

// Benchmark mode, enabled with --bench <num_frames>: after the capture warm-up frames, average the GPU pass and section times
// over num_frames frames, print them and exit.  The engine time is pinned as for --capture, so runs are comparable.
static int bench_num_frames = 0;
static int bench_frames_done = 0;
static double bench_section_time_sums[OpenGLEngine::NUM_GPU_SECTIONS] = {};
static OpenGLEngine::GPUPassTimes bench_pass_time_sums = {};

// --ssao: enable SSAO, SSGI and SSR, which are off by default.
static bool enable_ssao = false;

// --refl-sphere: add a large smooth metal sphere in front of the default camera, so that most of the screen is reflective.
static bool add_refl_sphere = false;

// --res <w> <h>: window size.
static int window_w = 1600;
static int window_h = 1000;

float simplification_rel_err = 0.004f;
bool sloppy_simplify = false;
BatchedMeshRef orig_batched_mesh;


class TestBedGLUICallbacks : public GLUICallbacks
{
public:
	TestBedGLUICallbacks() : sys_cursor_arrow(NULL), sys_cursor_Ibeam(NULL) {}

	virtual void startTextInput()
	{
		conPrint("startTextInput");
		SDL_StartTextInput();
	}

	virtual void stopTextInput()
	{
		conPrint("stopTextInput");
		SDL_StopTextInput();
	}

	virtual void setMouseCursor(MouseCursor cursor)
	{
		//conPrint("setMouseCursor");
		if(cursor == MouseCursor_Arrow)
		{
			if(!sys_cursor_arrow)
				sys_cursor_arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_ARROW);
			SDL_SetCursor(sys_cursor_arrow);
		}
		else if(cursor == MouseCursor_IBeam)
		{
			if(!sys_cursor_Ibeam)
				sys_cursor_Ibeam = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_IBEAM);
			SDL_SetCursor(sys_cursor_Ibeam);
		}
		else
			assert(0);
	}

	SDL_Cursor* sys_cursor_arrow;
	SDL_Cursor* sys_cursor_Ibeam;
};




// Draws the scene into an offscreen buffer and writes it to a PNG.  Goes via
// OpenGLEngine::drawToBufferAndReturnImageMap() rather than reading back the window, so the result doesn't
// depend on the window being visible, unoccluded or in focus.
// Note that this leaves its own framebuffer bound, so the frame it is called from may present incorrectly.
static void writeScreenshot(const std::string& path)
{
	try
	{
		ImageMapUInt8Ref map = opengl_engine->drawToBufferAndReturnImageMap();
		PNGDecoder::write(*map, path);

		conPrint("Wrote screenshot to " + path);
	}
	catch(glare::Exception& e)
	{
		conPrint("Failed to write screenshot: " + e.what());
	}
}


static void applyCloudSettingOverrides(CloudGPUSettings& s)
{
	for(size_t i=0; i<cloud_setting_overrides.size(); ++i)
	{
		const std::string& name = cloud_setting_overrides[i].first;
		const float val         = cloud_setting_overrides[i].second;

		if     (name == "bottom_z")         s.bottom_z = val;
		else if(name == "top_z")            s.top_z = val;
		else if(name == "coverage_bias")    s.coverage_bias = val;
		else if(name == "density")          s.density = val;
		else if(name == "shape_period")     s.shape_period = val;
		else if(name == "detail_period")    s.detail_period = val;
		else if(name == "wind_speed")       s.wind_speed = val;
		else if(name == "max_march_dist")   s.max_march_dist = val;
		else if(name == "light_march_dist") s.light_march_dist = val;
		else if(name == "sun_factor")       s.sun_factor = val;
		else if(name == "ambient_factor")   s.ambient_factor = val;
		else if(name == "detail_fade_dist") s.detail_fade_dist = val;
		else if(name == "powder_dist")      s.powder_dist = val;
		else if(name == "ground_albedo")    s.ground_albedo = val;
		else if(name == "shape_vertical_scale") s.shape_vertical_scale = val;
		else
			throw glare::Exception("Unknown cloud setting '" + name + "'");
	}
}


// Reads the value following argv[i], advancing i past it.
static std::string parseArgValue(int argc, char** argv, int& i, const std::string& arg_name)
{
	if(i + 1 >= argc)
		throw glare::Exception("Expected a value after " + arg_name);

	return std::string(argv[++i]);
}


int main(int argc, char** argv)
{
	try
	{
		Clock::init();

		for(int i=1; i<argc; ++i)
		{
			const std::string arg(argv[i]);

			if(arg == "--capture")              capture_path = parseArgValue(argc, argv, i, arg);
			else if(arg == "--capture-frames")  capture_after_num_frames = stringToInt(parseArgValue(argc, argv, i, arg));
			else if(arg == "--capture-time")    capture_time = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
			else if(arg == "--cam-pos")
			{
				const float x = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
				const float y = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
				const float z = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
				cam_pos = Vec4f(x, y, z, 1);
			}
			else if(arg == "--cam-angles") // phi (heading, radians), theta (0 = straight up, pi/2 = horizontal)
			{
				cam_phi   = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
				cam_theta = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
			}
			else if(arg == "--sun-angles") // phi (azimuth, radians), theta (0 = overhead, pi/2 = at the horizon)
			{
				sun_phi   = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
				sun_theta = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
			}
			else if(arg == "--dump-cloud-noise") dump_cloud_noise_dir = parseArgValue(argc, argv, i, arg);
			else if(arg == "--water") add_water_plane = true;
			else if(arg == "--water-level") water_level_z = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
			else if(arg == "--bench") bench_num_frames = stringToInt(parseArgValue(argc, argv, i, arg));
			else if(arg == "--ssao") enable_ssao = true;
			else if(arg == "--refl-sphere") add_refl_sphere = true;
			else if(arg == "--res")
			{
				window_w = stringToInt(parseArgValue(argc, argv, i, arg));
				window_h = stringToInt(parseArgValue(argc, argv, i, arg));
			}
			else if(arg == "--shadow-test") { add_water_plane = false; claude_temp_shadow_test = true; } // CLAUDE_TEMP_DISABLE
			else if(arg == "--dump-cloud-env") dump_cloud_env_path = parseArgValue(argc, argv, i, arg);
			else if(arg == "--cloud-env-pattern") cloud_env_debug_pattern = stringToInt(parseArgValue(argc, argv, i, arg));
			else if(arg == "--cloud") // e.g. --cloud shape_period 2500.  See applyCloudSettingOverrides().
			{
				const std::string name = parseArgValue(argc, argv, i, arg);
				const float val = (float)stringToDouble(parseArgValue(argc, argv, i, arg));
				cloud_setting_overrides.push_back(std::make_pair(name, val));
			}
			else
				throw glare::Exception("Unknown command line argument '" + arg + "'");
		}

		if(!dump_cloud_noise_dir.empty()) // Doesn't need a GL context, so do it before any of the SDL setup.
		{
			glare::TaskManager task_manager("cloud noise task manager", myClamp<size_t>(PlatformUtils::getNumLogicalProcessors(), 1, 512));
			CloudNoise::writeDebugSlices(dump_cloud_noise_dir, task_manager);
			return 0;
		}


	//	TextRenderer::test();
	//	return 0;//TEMP


		timer = new Timer();
		time_since_last_frame = new Timer();
		stats_timer = new Timer();
		diagnostics_timer = new Timer();


		//=========================== Init SDL and OpenGL ================================
		if(SDL_Init(SDL_INIT_VIDEO) != 0)
			throw glare::Exception("SDL_Init Error: " + std::string(SDL_GetError()));


		// Set GL attributes, needs to be done before window creation.


#if EMSCRIPTEN
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
		SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
		setGLAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
#else
		setGLAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 4); // We need to request a specific version for a core profile.
		setGLAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 6);
		setGLAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);

		// Without a debug context the driver invokes the debug callback but supplies no message text.
		setGLAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_DEBUG_FLAG);

		setGLAttribute(SDL_GL_MULTISAMPLESAMPLES, 4);
#endif

		int primary_W = window_w;
		int primary_H = window_h;
#if EMSCRIPTEN
		//int width, height;
		//emscripten_get_canvas_element_size("canvas", &width, &height);
		//primary_W = (int)width;
		//primary_H = (int)height;
#endif
		

		win = SDL_CreateWindow("Testbed", 100, 100, primary_W, primary_H, SDL_WINDOW_OPENGL | SDL_WINDOW_SHOWN | SDL_WINDOW_RESIZABLE);
		if(win == nullptr)
			throw glare::Exception("SDL_CreateWindow Error: " + std::string(SDL_GetError()));


		gl_context = SDL_GL_CreateContext(win);
		if(!gl_context)
			throw glare::Exception("OpenGL context could not be created! SDL Error: " + std::string(SDL_GetError()));


#if !defined(EMSCRIPTEN)
		gl3wInit();
#endif


		// Initialise ImGUI
		ImGui::CreateContext();

		ImGui_ImplSDL2_InitForOpenGL(win, gl_context);
		ImGui_ImplOpenGL3_Init();


		// Create OpenGL engine
		OpenGLEngineSettings settings;
		settings.compress_textures = true;
		settings.shadow_mapping = true;
		settings.depth_fog = true;
		settings.render_water_caustics = add_water_plane;
		settings.allow_multi_draw_indirect = false; // TEMP
		settings.allow_bindless_textures = false; // TEMP
		settings.enable_debug_output = true;
		settings.volumetric_clouds_support = true;
#if defined(EMSCRIPTEN)
		settings.use_general_arena_mem_allocator = false;
#endif
		opengl_engine = new OpenGLEngine(settings);

		const std::string base_src_dir(BASE_SOURCE_DIR);

#if defined(EMSCRIPTEN)
		const std::string data_dir = "/data";
#else
		const std::string data_dir = PlatformUtils::getEnvironmentVariable("GLARE_CORE_TRUNK_DIR") + "/opengl";
#endif
		
		// Create main task manager.
		// This is for doing work like texture compression and EXR loading, that will be created by LoadTextureTasks etc.
		// Alloc these on the heap as Emscripten may have issues with stack-allocated objects before the emscripten_set_main_loop() call.
#if defined(EMSCRIPTEN)
		const size_t main_task_manager_num_threads = myClamp<size_t>(PlatformUtils::getNumLogicalProcessors(), 1, 8);
#else
		const size_t main_task_manager_num_threads = myClamp<size_t>(PlatformUtils::getNumLogicalProcessors(), 1, 512);
#endif
		glare::TaskManager* main_task_manager = new glare::TaskManager("main task manager", main_task_manager_num_threads);
		main_task_manager->setThreadPriorities(MyThread::Priority_Lowest);


		// Create high-priority task manager.
		// For short, processor intensive tasks that the main thread depends on, such as computing animation data for the current frame, or executing Jolt physics tasks.
#if defined(EMSCRIPTEN)
		const size_t high_priority_task_manager_num_threads = myClamp<size_t>(PlatformUtils::getNumLogicalProcessors(), 1, 8);
#else
		const size_t high_priority_task_manager_num_threads = myClamp<size_t>(PlatformUtils::getNumLogicalProcessors(), 1, 512);
#endif
		glare::TaskManager* high_priority_task_manager = new glare::TaskManager("high_priority_task_manager", high_priority_task_manager_num_threads);


		//Reference<glare::Allocator> mem_allocator = new glare::GeneralMemAllocator(/*arena_size_B=*/2 * 1024 * 1024 * 1024ull);
		//Reference<glare::Allocator> mem_allocator = new glare::LimitedAllocator(/*max_size_B=*/1536 * 1024 * 1024ull);
		Reference<glare::Allocator> mem_allocator = new glare::MallocAllocator();


		opengl_engine->initialise(data_dir, NULL, &print_output, main_task_manager, high_priority_task_manager, mem_allocator);
		if(!opengl_engine->initSucceeded())
			throw glare::Exception("OpenGL init failed: " + opengl_engine->getInitialisationErrorMsg());

		// The engine defaults to zero bloom strength, which skips the bloom pass entirely.
		opengl_engine->getCurrentScene()->bloom_strength = 0.3f;

		if(add_water_plane)
		{
			// Loads the caustic texture from data_dir/gl_data.
			BasisDecoder::init();
			async_texture_loader = new AsyncTextureLoader(/*local_path_prefix=*/data_dir, opengl_engine.ptr());
			opengl_engine->startAsyncLoadingData(async_texture_loader.ptr());
		}

		if(enable_ssao)
			opengl_engine->setSSAOEnabled(true);
		if(bench_num_frames > 0)
			opengl_engine->setProfilingEnabled(true);
		opengl_engine->setViewportDims(primary_W, primary_H);

#if defined(EMSCRIPTEN)
		const std::string base_dir = "/data";
#else
		const std::string base_dir = ".";
#endif


		// NOTE: this code is also in MainWindow.cpp
#if defined(_WIN32)
		const std::string font_path       = PlatformUtils::getFontsDirPath() + "/Segoeui.ttf"; // SegoeUI is shipped with Windows 7 onwards: https://learn.microsoft.com/en-us/typography/fonts/windows_7_font_list
		const std::string emoji_font_path = PlatformUtils::getFontsDirPath() + "/Seguiemj.ttf";
#elif defined(__APPLE__)
		const std::string font_path       = "/System/Library/Fonts/SFNS.ttf";
		const std::string emoji_font_path = "/System/Library/Fonts/SFNS.ttf";
#else
		// Linux:
		const std::string font_path       = base_dir + "/data/resources/TruenoLight-E2pg.otf";
		const std::string emoji_font_path = base_dir + "/data/resources/TruenoLight-E2pg.otf"; 
#endif


		TextRendererRef text_renderer = new TextRenderer();
		
		TextRendererFontFaceSizeSetRef fonts       = new TextRendererFontFaceSizeSet(text_renderer, font_path);
		TextRendererFontFaceSizeSetRef emoji_fonts = new TextRendererFontFaceSizeSet(text_renderer, emoji_font_path);

		gl_ui = new GLUI();

		gl_ui->callbacks = new TestBedGLUICallbacks();

		glare::StackAllocator stack_allocator(1024 * 1024 * 16);

		gl_ui->create(opengl_engine, /*device pixel ratio=*/1.f, fonts, emoji_fonts, &stack_allocator);
		
		
		std::vector<GLUITextRef> texts;
#if 0
		// Add some text
		
		{
			GLUIText::CreateArgs text_create_args;

			GLUITextRef text = new GLUIText(*gl_ui, "A B C D", /*botleft=*/Vec2f(-1.0f, -0.1f), text_create_args);
			
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}

		// Create some Emoji text
		{
			//text->create(*gl_ui, opengl_engine, UTF8Utils::encodeCodePoint(0x2639), /*botleft=*/Vec2f(-1.0, -0.6), Colour3f(1,1,1)); // https://unicodelookup.com/#face/1
			GLUIText::CreateArgs text_create_args;

			// https://unicode.org/emoji/charts/full-emoji-list.html#1f600, https://unicode.org/emoji/charts/full-emoji-list.html#1f60e, https://unicode.org/emoji/charts/full-emoji-list.html#1f4af
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, 
				UTF8Utils::encodeCodePoint(0x1F600) + 
				UTF8Utils::encodeCodePoint(0x1F60E) + 
				UTF8Utils::encodeCodePoint(0x1f4af), 
				/*botleft=*/Vec2f(0, -0.2f), text_create_args); 
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}

		{
			//text->create(*gl_ui, opengl_engine, UTF8Utils::encodeCodePoint(0x393), /*botleft=*/Vec2f(-1.0, -0.4), Colour3f(1,1,1)); // "U+1F600"
			GLUIText::CreateArgs text_create_args;
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, UTF8Utils::encodeCodePoint(0x3B1) + UTF8Utils::encodeCodePoint(0x3B2) + UTF8Utils::encodeCodePoint(0x3B3), /*botleft=*/Vec2f(-1.0f, -0.4f), text_create_args); // alpha  beta gamma
			//text->create(*gl_ui, opengl_engine, UTF8Utils::encodeCodePoint(0x1F600), /*botleft=*/Vec2f(-1.0, -0.4), Colour3f(1,1,1)); // "U+1F600"
			
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}
		{
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, "ghA", /*botleft=*/Vec2f(-1.0f, -0.2f), GLUIText::CreateArgs());
			
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}
		{
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, "abcdefghijklmnopqrstuvwxyz", /*botleft=*/Vec2f(-1.0f, 0.0f), GLUIText::CreateArgs());
			
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}
		{
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", /*botleft=*/Vec2f(-1.0f, 0.2f), GLUIText::CreateArgs());
			
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}
		{
			GLUIText::CreateArgs args;
			args.font_size_px = 18;
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, "ABCDEFGHIJKLMNOPQRSTUVWXYZ", /*botleft=*/Vec2f(-1.0f, 0.1f), args);
			
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}

		{
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, "0123456789!@#$%^&*()", /*botleft=*/Vec2f(-1.0f, 0.4f), GLUIText::CreateArgs());
			
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}

		// Add text-view widget
		//{
		//	GLUITextView::CreateArgs create_args;
		//	GLUITextViewRef text_view = new GLUITextView(*gl_ui, opengl_engine, "abc ABC 0123456789 !@#$%^&*()", /*botleft=*/Vec2f(0.0f, 0.0f), create_args);
		//	
		//	gl_ui->addWidget(text_view);
		//}

		//// Add text-view widget
		//{
		//	GLUITextView::CreateArgs create_args;
		//	GLUITextViewRef text_view = new GLUITextView(*gl_ui, opengl_engine, "abc ABC 0123456789 !@#$%^&*()", /*botleft=*/Vec2f(0.0f, 0.1f), create_args);
		//	create_args.font_size_px = 60;
		//	
		//	gl_ui->addWidget(text_view);

		// Add text-view widget
		//{
		//	GLUITextView::CreateArgs create_args;
		//	create_args.max_width = gl_ui->getUIWidthForDevIndepPixelWidth(100);
		//	GLUITextViewRef text_view = new GLUITextView(*gl_ui, opengl_engine, "abcdefghijklmnopqrstuvwxyz", /*botleft=*/Vec2f(0.0f, 0.1f), create_args);
		//	create_args.font_size_px = 60;
		//	
		//	gl_ui->addWidget(text_view);
		//}
#endif


#if 0
		// Add text-view widget
		{
			GLUITextView::CreateArgs create_args;
			create_args.font_size_px = 30;
			GLUITextViewRef text_view = new GLUITextView(*gl_ui, opengl_engine, "abc ABC 0123456789 !@#$%^&*()", /*botleft=*/Vec2f(0.0f, 0.1f), create_args);
			
			gl_ui->addWidget(text_view);
		}

		for(int i=8; i<40; ++i)
		{
			GLUIText::CreateArgs args;
			args.font_size_px = i;
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, "aaAAbbBB", /*botleft=*/Vec2f(-1.0f, gl_ui->getViewportMinMaxY() - (i - 8) * 0.05f), args);
			
			//gl_ui->addWidget(text);
			texts.push_back(text);
		}

		{
			GLUIText::CreateArgs args;
			args.font_size_px = 72;
			GLUITextRef text = new GLUIText(*gl_ui, opengl_engine, "aaAAbbBB", /*botleft=*/Vec2f(0, 0.3f), args);
			//text->overlay_ob->ob_to_world_matrix = 
			texts.push_back(text);
		}

		// Add a line edit box
		{
			GLUILineEdit::CreateArgs create_args;
			create_args.width = 0.8f;
			create_args.background_colour = Colour3f(0.0f);
			create_args.background_alpha = 0.8f;
			create_args.font_size_px = 14;
			GLUILineEditRef line_edit = new GLUILineEdit(*gl_ui, opengl_engine, /*botleft=*/Vec2f(0.0f, -0.1f), create_args);

			GLUILineEdit* line_edit_ptr = line_edit.ptr();
			line_edit->on_enter_pressed = [line_edit_ptr](){ conPrint("Enter pressed on line edit 1"); line_edit_ptr->clear(); };

			gl_ui->addWidget(line_edit);
		}

		// Add another line edit box
		{
			GLUILineEdit::CreateArgs create_args;
			create_args.width = 0.8f;
			create_args.background_colour = Colour3f(0.0f);
			create_args.background_alpha = 0.8f;
			create_args.font_size_px = 18;
			GLUILineEditRef line_edit = new GLUILineEdit(*gl_ui, opengl_engine, /*botleft=*/Vec2f(0.0f, -0.3f), create_args);

			line_edit->on_enter_pressed = [](){ conPrint("Enter pressed on line edit 2"); };

			gl_ui->addWidget(line_edit);
		}
#endif



		// Create a 3d in-world text object with SDF
		if(false)
		{
			{
				int i = 0;
				const int font_size_px = 42;
				const std::string use_text = "Emoji: " + UTF8Utils::encodeCodePoint(0x1F600) + UTF8Utils::encodeCodePoint(0x1F60E) + UTF8Utils::encodeCodePoint(0x1f4af);

				Rect2f rect_os, line_box_rect_os;
				for(int z=0; z<1; ++z)
				{
					OpenGLTextureRef atlas_texture;
					std::vector<GLUIText::CharPositionInfo> char_positions_font_coords;
					Reference<OpenGLMeshRenderData> meshdata = GLUIText::makeMeshDataForText(opengl_engine.ptr(), gl_ui->font_char_text_cache.ptr(), gl_ui->getFonts(), gl_ui->getEmojiFonts(), use_text, 
						/*font size px=*/font_size_px, /*line spacing px=*/font_size_px * 1.2f, /*vert_pos_scale=*/(1.f / font_size_px), /*render_SDF=*/true, stack_allocator, rect_os, line_box_rect_os, atlas_texture, char_positions_font_coords);

					GLObjectRef opengl_ob = opengl_engine->allocateObject();
					opengl_ob->mesh_data = meshdata;
					opengl_ob->materials.resize(1);
					//opengl_ob->materials[0].albedo_linear_rgb = Colour3f(1,0.5f, 0);
					opengl_ob->materials[0].albedo_texture = atlas_texture;
					opengl_ob->materials[0].alpha_blend = true; // Make use alpha blending
					opengl_ob->materials[0].sdf_text = true;
					opengl_ob->ob_to_world_matrix = Matrix4f::translationMatrix(-2, z * 5, 4 + i) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>());

					opengl_engine->addObject(opengl_ob);
				}
			}



			//for(int i=8; i<=72; i += 5)
			{
				int i = 0;
				const int font_size_px = 42;
				const std::string use_text = "size " + toString(font_size_px) + ": The quick brown fox jumps over the lazy dog";

				Rect2f rect_os, line_box_rect_os;
				for(int z=0; z<1; ++z)
				{
					OpenGLTextureRef atlas_texture;
					std::vector<GLUIText::CharPositionInfo> char_positions_font_coords;
					Reference<OpenGLMeshRenderData> meshdata = GLUIText::makeMeshDataForText(opengl_engine.ptr(), gl_ui->font_char_text_cache.ptr(), gl_ui->getFonts(), gl_ui->getEmojiFonts(), use_text, 
						/*font size px=*/font_size_px, /*line spacing px=*/font_size_px * 1.2f, /*vert_pos_scale=*/(1.f / font_size_px), /*render_SDF=*/true, stack_allocator, rect_os, line_box_rect_os, atlas_texture, char_positions_font_coords);

					GLObjectRef opengl_ob = opengl_engine->allocateObject();
					opengl_ob->mesh_data = meshdata;
					opengl_ob->materials.resize(1);
					opengl_ob->materials[0].albedo_linear_rgb = Colour3f(1,0.5f, 0);
					opengl_ob->materials[0].albedo_texture = atlas_texture;
					opengl_ob->materials[0].alpha_blend = true; // Make use alpha blending
					opengl_ob->materials[0].sdf_text = true;
					opengl_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, z * 5, 2 + i) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>());

					opengl_engine->addObject(opengl_ob);
				}
			}
		}

		gl_ui->font_char_text_cache->writeAtlasToDiskDebug("d:/files/atlas.png");
		


		//for(int i=0; i<10000; ++i)
		//{
		//	GLUITextRef text = new GLUIText();
		//	text->create(*gl_ui, opengl_engine, "0123456789!@#$%^&*()", /*botleft=*/Vec2f(-1.0f, 0.4f), Colour3f(1,1,1));
		//}

		if(false)
		{
			std::string text = FileUtils::readEntireFileTextMode("d:/files/neuromancer.txt");

			const std::vector<std::string> lines = ::split(text, '\n');

			PCG32 rng(1);
			Vec2f pos(-1,1);
			for(size_t i=0; i<lines.size(); ++i)
			{
				pos.y -= 0.002f;
				if(pos.y < -1.f)
				{
					pos.x += 0.25f;
					pos.y = 1;
				}
				//GLUIText::CreateArgs create_args;
				//create_args.colour = Colour3f(rng.unitRandom(), rng.unitRandom(),rng.unitRandom());
				//GLUITextRef linetext = new GLUIText(*gl_ui, opengl_engine, lines[i], /*botleft=*/pos, create_args);
				//texts.push_back(linetext);

				const int font_size_px= 42;

				Rect2f rect_os, line_box_rect_os;
				OpenGLTextureRef atlas_texture;
				std::vector<GLUIText::CharPositionInfo> char_positions_font_coords;
				Reference<OpenGLMeshRenderData> meshdata = GLUIText::makeMeshDataForText(opengl_engine.ptr(), gl_ui->font_char_text_cache.ptr(), gl_ui->getFonts(), gl_ui->getEmojiFonts(), lines[i], 
					/*font size px=*/font_size_px, /*line spacing px=*/font_size_px * 1.2f, /*vert_pos_scale=*/(1.f / font_size_px), /*render_SDF=*/true, stack_allocator, rect_os, line_box_rect_os, atlas_texture, char_positions_font_coords);

				GLObjectRef opengl_ob = opengl_engine->allocateObject();
				opengl_ob->mesh_data = meshdata;
				opengl_ob->materials.resize(1);
				opengl_ob->materials[0].albedo_linear_rgb = Colour3f(0.2f);
				opengl_ob->materials[0].albedo_texture = atlas_texture;
				opengl_ob->materials[0].alpha_blend = true; // Make use alpha blending
				opengl_ob->materials[0].sdf_text = true;
				opengl_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, i, 2) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>()) * Matrix4f::uniformScaleMatrix(0.2f);

				opengl_engine->addObject(opengl_ob);
			}
		}












		// NOTE: don't assign sun_phi/sun_theta here.  They already hold these values by default, and --sun-angles
		// may have overridden them.
		opengl_engine->setSunDir(normalise(Vec4f(std::cos(sun_phi) * sin(sun_theta), std::sin(sun_phi) * sin(sun_theta), cos(sun_theta), 0)));
		opengl_engine->setEnvMapTransform(Matrix3f::rotationMatrix(Vec3f(0,0,1), sun_phi));

		//---------------------- Set env material -------------------
		{
			OpenGLMaterial env_mat;
			opengl_engine->setEnvMat(env_mat);
		}
		opengl_engine->setCirrusTexture(opengl_engine->getTexture(base_dir + "/resources/cirrus.exr"));

		//---------------------- Add light -------------------
		{
			GLLightRef light = new GLLight();
			light->gpu_data.pos = Vec4f(0, 8, 4, 1);
			light->gpu_data.dir = normalise(Vec4f(0, 1, -1, 0));
			light->gpu_data.col = Colour4f(0, 3.0e10f, 3.0e10f, 0);

			//opengl_engine->addLight(light);
		}

		//----------------------- Make ground plane -----------------------
		{
			GLObjectRef ground_plane = new GLObject();
			ground_plane->mesh_data = MeshPrimitiveBuilding::makeQuadMesh(*opengl_engine->vert_buf_allocator, Vec4f(1,0,0,0), Vec4f(0,1,0,0), 16);
			const float scale = 1000.f;
			ground_plane->ob_to_world_matrix = Matrix4f::uniformScaleMatrix(scale) * Matrix4f::translationMatrix(-0.5f, -0.5f, 0);
			ground_plane->materials.resize(1);
			ground_plane->materials[0].albedo_texture = opengl_engine->getTexture(base_dir + "/resources/obstacle.png");
			ground_plane->materials[0].tex_matrix = Matrix2f(scale, 0, 0, scale);

			opengl_engine->addObject(ground_plane);
		}

		if(claude_temp_shadow_test) // CLAUDE_TEMP_DISABLE
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = opengl_engine->getCubeMeshData();
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(-1, 4, 0) * Matrix4f::scaleMatrix(2, 1, 8);
			ob->materials.resize(1);
			ob->materials[0].albedo_linear_rgb = Colour3f(0.7f);
			opengl_engine->addObject(ob);
		}

		if(add_refl_sphere)
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = opengl_engine->getSphereMeshData();
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, 1, 2) * Matrix4f::uniformScaleMatrix(4.f);
			ob->materials.resize(1);
			ob->materials[0].albedo_linear_rgb = Colour3f(0.9f);
			ob->materials[0].metallic_frac = 1;
			ob->materials[0].roughness = 0.05f;
			opengl_engine->addObject(ob);
		}

		// Smooth metal cube, rotated 45 degrees around z, so that its two visible faces reflect in opposite directions.
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = opengl_engine->getCubeMeshData();
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, 3, 0) * Matrix4f::rotationAroundZAxis(Maths::pi<float>() / 4) * Matrix4f::uniformScaleMatrix(2.f) * Matrix4f::translationMatrix(-0.5f, -0.5f, 0);
			ob->materials.resize(1);
			ob->materials[0].albedo_linear_rgb = Colour3f(0.9f);
			ob->materials[0].metallic_frac = 1;
			ob->materials[0].roughness = 0.1f;
			opengl_engine->addObject(ob);
		}

		//--------------------------- Load model -------------------------------
#if defined(EMSCRIPTEN)
		const std::string model_dir = "/data";
#else
		const std::string model_dir = "C:\\Users\\nick\\Downloads";
#endif

		GLTFLoadedData gltf_data;
		Timer timer2;
		//BatchedMeshRef batched_mesh = FormatDecoderGLTF::loadGLTFFile("C:\\Users\\nick\\Downloads\\SciFiHelmet.gltf", gltf_data);
	//	BatchedMeshRef batched_mesh = FormatDecoderGLTF::loadGLTFFile(model_dir + "/DamagedHelmet.gltf", gltf_data);
		//BatchedMeshRef batched_mesh = BatchedMesh::readFromFile("D:\\files\\Saeule_6row_obj_4065354431801582820.bmesh");
		//BatchedMeshRef batched_mesh = BatchedMesh::readFromFile("D:\\models\\room2_WindowsFLAT_glb_13600392068904710101.bmesh");
		//BatchedMeshRef batched_mesh = BatchedMesh::readFromFile("D:\\models\\Station_Cleaned__OMPTIMIZED__CENTRAL_FLIPPED__noBin_glb_13427799269604943069.bmesh");


		//BatchedMeshRef batched_mesh = BatchedMesh::readFromFile("D:\\tempfiles\\chunk_256_0_0.bmesh", mem_allocator.ptr());
		//orig_batched_mesh = BatchedMesh::readFromFile("D:\\models\\7_15_glb_380909011261854398_bmesh_12464124253678907707.bmesh", mem_allocator.ptr());
		orig_batched_mesh = BatchedMesh::readFromFile("D:\\models\\1_15_glb_3073293991035443013.bmesh", mem_allocator.ptr());
		//orig_batched_mesh = BatchedMesh::readFromFile("D:\\models\\starship_scene_gltf_4320626290993490853.bmesh", mem_allocator.ptr());

		conPrint("loadGLTFFile time: " + timer2.elapsedString());

		conPrint("===original mesh===");
		conPrint("tris:  " + toString(orig_batched_mesh->numIndices() / 3));
		conPrint("verts: " + toString(orig_batched_mesh->numVerts()));

		// Simplify mesh
	//	const float target_error_rel = 0.001f;
	//	const float target_error_abs = batched_mesh->aabb_os.longestLength() * target_error_rel;
	//	BatchedMeshRef simplified_mesh = MeshSimplification::buildSimplifiedMesh(*batched_mesh, /*target reduction ratio=*/100000.0f, /*target error=*/target_error_abs, /*sloppy=*/false);
	//
	//	conPrint("===simplified mesh===");
	//	conPrint("tris:  " + toString(simplified_mesh->numIndices() / 3));
	//	conPrint("verts: " + toString(simplified_mesh->numVerts()));
	//
		OpenGLMeshRenderDataRef test_mesh_data = GLMeshBuilding::buildBatchedMesh(opengl_engine->vert_buf_allocator.ptr(), orig_batched_mesh, /*skip opengl calls=*/false);
	//	OpenGLMeshRenderDataRef simplified_mesh_data = GLMeshBuilding::buildBatchedMesh(opengl_engine->vert_buf_allocator.ptr(), simplified_mesh, /*skip opengl calls=*/false);
		//OpenGLMeshRenderDataRef test_mesh_data = MeshPrimitiveBuilding::makeCubeMesh(*opengl_engine->vert_buf_allocator);
		
		PCG32 rng(1);

		// Add cube
		//GLObjectRef cube_ob;
		//{
		//	cube_ob = new GLObject();
		//	cube_ob->mesh_data = opengl_engine->getCubeMeshData();;
		//	cube_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, 0, 3);
		//	cube_ob->materials.resize(1);
		//	cube_ob->materials[0].albedo_linear_rgb = Colour3f(1,0,0);
		//	opengl_engine->addObject(cube_ob);
		//}

		//// Add sphere
		//GLObjectRef sphere_ob;
		//{
		//	sphere_ob = new GLObject();
		//	sphere_ob->mesh_data = opengl_engine->getSphereMeshData();;
		//	sphere_ob->ob_to_world_matrix = Matrix4f::translationMatrix(3, 0, 3);
		//	sphere_ob->materials.resize(1);
		//	sphere_ob->materials[0].albedo_linear_rgb = Colour3f(0,1,0);
		//	opengl_engine->addObject(sphere_ob);
		//}

		if(false)
		{
			GLObjectRef ob = new GLObject();
			main_test_ob = ob;
			ob->mesh_data = test_mesh_data;
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(-1, 0, 1) * Matrix4f::rotationAroundZAxis(Maths::pi_2<float>()) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>()) *
				Matrix4f::uniformScaleMatrix(10.f);
			ob->materials.resize(test_mesh_data->num_materials_referenced);


			//ob->materials[0].albedo_texture = opengl_engine->getTexture("D:\\tempfiles\\atlas_256_0_0.png");

			/*{
				TextureParams params;
				params.use_sRGB = false;
				params.allow_compression = false;
				//ob->materials[0].normal_map = opengl_engine->getTexture("C:\\Users\\nick\\Downloads\\SciFiHelmet_Normal.png", params);
				ob->materials[0].normal_map = opengl_engine->getTexture(model_dir + "/Default_normal.jpg", params);
			}
			ob->materials[0].albedo_texture = opengl_engine->getTexture(model_dir + "/Default_albedo.jpg");
			
			{
				TextureParams params;
				params.use_sRGB = false;
				ob->materials[0].metallic_roughness_texture = opengl_engine->getTexture(model_dir + "/Default_metalRoughness.jpg", params);
				ob->materials[0].metallic_frac = 1;
				ob->materials[0].roughness = 1;
			}
			
			ob->materials[0].emission_texture = opengl_engine->getTexture(model_dir + "/Default_emissive.jpg");
			ob->materials[0].emission_scale = 3.0f; // 3.0e9f;*/
			//opengl_engine->addObjectAndLoadTexturesImmediately(ob);
			opengl_engine->addObject(ob);
		}

		//if(true)
		//{
		//	GLObjectRef ob = new GLObject();
		//	main_test_ob = ob;
		//	ob->mesh_data = simplified_mesh_data;
		//	ob->ob_to_world_matrix = Matrix4f::translationMatrix(1, 0, 1) * Matrix4f::rotationAroundZAxis(Maths::pi_2<float>()) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>()) *
		//		Matrix4f::uniformScaleMatrix(10.f);
		//	ob->materials.resize(simplified_mesh_data->num_materials_referenced);
		//
		//	opengl_engine->addObject(ob);
		//}
#if 0
		// Add imposter
		{
			GLObjectRef ob = new GLObject();
			main_test_ob = ob;
			ob->mesh_data = test_mesh_data;
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(1, 0, 3) * Matrix4f::rotationAroundZAxis(Maths::pi_2<float>()) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>()) *
				Matrix4f::uniformScaleMatrix(1);
			ob->materials.resize(1);

			ob->materials[0].albedo_texture = opengl_engine->getTexture(model_dir + "/Default_albedo.jpg");
			ob->materials[0].imposter = true;
			ob->materials[0].begin_fade_out_distance = 1000;
			ob->materials[0].end_fade_out_distance = 2000;
			
			
			opengl_engine->addObjectAndLoadTexturesImmediately(ob);
		}

		// Add water object
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = test_mesh_data;
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(30, 0, 3) * Matrix4f::rotationAroundZAxis(Maths::pi_2<float>()) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>()) *
				Matrix4f::uniformScaleMatrix(10);
			ob->materials.resize(1);

			ob->materials[0].albedo_texture = opengl_engine->getTexture(model_dir + "/Default_albedo.jpg");
			//ob->materials[0].imposter = true;
			ob->materials[0].begin_fade_out_distance = 1000;
			ob->materials[0].end_fade_out_distance = 2000;

			ob->materials[0].water = true;
			
			
			opengl_engine->addObjectAndLoadTexturesImmediately(ob);
		}

		// Add overlay object
		{
			OverlayObjectRef overlay_ob = new OverlayObject();
			overlay_ob->mesh_data = opengl_engine->getUnitQuadMeshData();
			//overlay_ob->material.albedo_linear_rgb = button_colour;
			TextureParams tex_params;
			tex_params.allow_compression = false;
			overlay_ob->material.albedo_texture = opengl_engine->getTexture(model_dir + "/Default_albedo.jpg", tex_params);
			overlay_ob->material.tex_matrix = Matrix2f(1,0,0,-1);


			const float y_scale = 1.f;// opengl_engine->getViewPortAspectRatio();

			Vec2f botleft(0.65f, 0.65f);
			Vec2f dims(0.3f);
			const float z = -0.999f;
			overlay_ob->ob_to_world_matrix = Matrix4f::translationMatrix(botleft.x, botleft.y * y_scale, z) * Matrix4f::scaleMatrix(dims.x, dims.y * y_scale, 1);

			opengl_engine->addOverlayObject(overlay_ob);
		}

		// Add terrain object
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = opengl_engine->getCubeMeshData();
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(-30, 0, 3) * Matrix4f::uniformScaleMatrix(10);
			ob->materials.resize(1);

			ob->materials[0].terrain = true;
			
			opengl_engine->addObjectAndLoadTexturesImmediately(ob);
		}

		// Add transparent object
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = opengl_engine->getCubeMeshData();
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(-30, 0, 15) * Matrix4f::uniformScaleMatrix(10);
			ob->materials.resize(1);

			ob->materials[0].transparent = true;
			ob->materials[0].alpha = 0.5;
			
			opengl_engine->addObjectAndLoadTexturesImmediately(ob);
		}

		// Add decal object
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = opengl_engine->getCubeMeshData();
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(-40, 0, 0.5) * Matrix4f::uniformScaleMatrix(5);
			ob->materials.resize(1);

			ob->materials[0].decal = true;
			ob->materials[0].albedo_texture = opengl_engine->getTexture(model_dir + "/Default_albedo.jpg");
			
			opengl_engine->addObjectAndLoadTexturesImmediately(ob);
		}

		// Add participating media object
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = opengl_engine->getSpriteQuadMeshData();
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(-50, 0, 5) * Matrix4f::uniformScaleMatrix(5);
			ob->materials.resize(1);

			ob->materials[0].participating_media = true;
			ob->materials[0].albedo_texture = opengl_engine->getTexture(model_dir + "/Default_albedo.jpg");

			opengl_engine->addObjectAndLoadTexturesImmediately(ob);
		}
#endif


		if(add_water_plane)
		{
			GLObjectRef ob = new GLObject();
			// Same mesh the ground plane uses, so the winding is known to face up.
			ob->mesh_data = MeshPrimitiveBuilding::makeQuadMesh(*opengl_engine->vert_buf_allocator, Vec4f(1,0,0,0), Vec4f(0,1,0,0), 16);

			const float w = 40000;
			ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, 0, water_level_z) * Matrix4f::uniformScaleMatrix(w) * Matrix4f::translationMatrix(-0.5f, -0.5f, 0);
			ob->materials.resize(1);
			ob->materials[0].water = true;

			opengl_engine->addObject(ob);

			// The shaders take the water height from the scene, for underwater lighting, so it has to match the plane.
			opengl_engine->getCurrentScene()->water_level_z = water_level_z;
		}


#if 0
		std::vector<GLObjectRef> obs;
		const float cube_w = 0.2f;
		for(int i=0; i<10000; ++i) // 1000 hangs
		{
			GLObjectRef ob = new GLObject();
			ob->mesh_data = test_mesh_data;
			ob->ob_to_world_matrix = Matrix4f::translationMatrix((float)(i / 64), (float)(i % 64), cube_w/2) * /*Matrix4f::rotationAroundXAxis(Maths::pi_2<float>()) * */
				Matrix4f::uniformScaleMatrix(cube_w) * Matrix4f::translationMatrix(Vec4f(-0.5f));
			ob->materials.resize(test_mesh_data->num_materials_referenced);
			//ob->materials[0].albedo_texture = opengl_engine->getTexture(base_dir + "/resources/obstacle.png");
			//ob->materials[0].tex_matrix = Matrix2f(10.f, 0, 0, 10.f);

			//uint8 r, g, b;
			uint8 col[3] = { (uint8)rng.nextUInt(256), (uint8)rng.nextUInt(256), (uint8)rng.nextUInt(256) };
			ImageMapUInt8Ref map = new ImageMapUInt8(16, 16, 3);
			for(size_t z=0; z<map->numPixels(); ++z)
			{
				map->getData()[z * 3 + 0] = col[0];
				map->getData()[z * 3 + 1] = col[1];
				map->getData()[z * 3 + 2] = (uint8)rng.nextUInt(256);
			}

			ob->materials[0].albedo_texture = opengl_engine->getOrLoadOpenGLTextureForMap2D(OpenGLTextureKey("tex " + toString(i)), *map);

			opengl_engine->addObject(ob);

			obs.push_back(ob);
		}
#endif

		
		applyCloudSettingOverrides(opengl_engine->getCurrentScene()->cloud_settings);
		opengl_engine->cloud_env_debug_pattern = cloud_env_debug_pattern;

		conPrint("Starting main loop...");
#if EMSCRIPTEN
		//emscripten_request_animation_frame_loop(doOneMainLoopIter, 0);

		emscripten_set_main_loop(doOneMainLoopIter, /*fps=*/0, /*simulate_infinite_loop=*/true);
#else
		//bool quit = false;
		while(!quit)
		{
			doOneMainLoopIter();
		}

		gl_ui = nullptr;

		SDL_Quit();

		orig_batched_mesh = NULL;
		test_mesh_data = NULL;
		main_test_ob = NULL;
		simplified_ob = NULL;
		opengl_engine = NULL;
#endif

		
		conPrint("main finished...");
		return 0;
	}
	catch(glare::Exception& e)
	{
		stdErrPrint(e.what());
		return 1;
	}
}


static inline Key getKeyForSDLKey(SDL_Keycode sym)
{
	switch(sym)
	{
	case SDLK_ESCAPE: return Key_Escape;
	case SDLK_BACKSPACE: return Key_Backspace;
	case SDLK_DELETE: return Key_Delete;
	case SDLK_SPACE: return Key_Space;
	case SDLK_RETURN: return Key_Return;
	case SDLK_LEFTBRACKET: return Key_LeftBracket;
	case SDLK_RIGHTBRACKET: return Key_RightBracket;
	case SDLK_PAGEUP: return Key_PageUp;
	case SDLK_PAGEDOWN: return Key_PageDown;
	case SDLK_HOME: return Key_Home;
	case SDLK_END: return Key_End;
	case SDLK_EQUALS: return Key_Equals;
	case SDLK_PLUS: return Key_Plus;
	case SDLK_MINUS: return Key_Minus;
	case SDLK_LEFT: return Key_Left;
	case SDLK_RIGHT: return Key_Right;
	case SDLK_UP: return Key_Up;
	case SDLK_DOWN: return Key_Down;
	default: break;
	};

	if(sym >= SDLK_a && sym <= SDLK_z)
		return (Key)(Key_A + (sym - SDLK_a));

	if(sym >= SDLK_0 && sym <= SDLK_9)
		return (Key)(Key_0 + (sym - SDLK_0));

	if(sym >= SDLK_F1 && sym <= SDLK_F12)
		return (Key)(Key_F1 + (sym - SDLK_F1));

	return Key_None;
}


static uint32 convertSDLModifiers(SDL_Keymod sdl_keymod)
{
	uint32 modifiers = 0;
	if((sdl_keymod & SDL_Keymod::KMOD_ALT) != 0)
		modifiers |= Modifiers::Alt;
	if((sdl_keymod & SDL_Keymod::KMOD_CTRL) != 0)
		modifiers |= Modifiers::Ctrl;
	if((sdl_keymod & SDL_Keymod::KMOD_SHIFT) != 0)
		modifiers |= Modifiers::Shift;
	return modifiers;
}


static uint32 convertSDLMouseButtonState(uint32 sdl_state)
{
	uint32 res = 0;
	if(sdl_state & SDL_BUTTON_LMASK) res |= (uint32)MouseButton::Left;
	if(sdl_state & SDL_BUTTON_MMASK) res |= (uint32)MouseButton::Middle;
	if(sdl_state & SDL_BUTTON_RMASK) res |= (uint32)MouseButton::Right;
	return res;
}


static void convertFromSDLKeyEvent(SDL_Event ev, KeyEvent& key_event)
{
	key_event.key = getKeyForSDLKey(ev.key.keysym.sym);
	key_event.native_virtual_key = 0; // TODO
	// TODO: set key_event.text

	key_event.modifiers = convertSDLModifiers((SDL_Keymod)ev.key.keysym.mod);

	/*if(key_event.key >= Key_A && key_event.key <= Key_Z)
		if(key_event.modifiers & Modifiers::Shift)
		key_event.text = std::string(1, (char)('a' + (key_event.key - Key_A)));*/
}


static void convertFromSDLTextInputEvent(SDL_Event ev, TextInputEvent& text_input_event)
{
	text_input_event.text = std::string(ev.text.text);
}


static Vec2f GLCoordsForGLWidgetPos(OpenGLEngine& gl_engine, const Vec2f widget_pos)
{
	const int vp_width  = gl_engine.getViewPortWidth();
	const int vp_height = gl_engine.getViewPortHeight();


	const int device_pixel_ratio = 1; // TEMP main_window->ui->glWidget->devicePixelRatio(); // For retina screens this is 2, meaning the gl viewport width is in physical pixels, of which have twice the density of qt pixel coordinates.
	const int use_vp_width  = vp_width  / device_pixel_ratio;
	const int use_vp_height = vp_height / device_pixel_ratio;


	return Vec2f(
		(widget_pos.x - use_vp_width /2) / (use_vp_width /2),
		-(widget_pos.y - use_vp_height/2) / (use_vp_height/2)
	);
}



static void doOneMainLoopIter(/*double time, void *userData*/)
{
	//conPrint("doOneMainLoopIter");
	//conPrint("doOneMainLoopIter, time: " + ::toString(time));

	//printVar(num_frames);
			//const double cur_time = timer.elapsed();
			//const float cur_time = (float)timer.elapsed();

		if(SDL_GL_MakeCurrent(win, gl_context) != 0)
			conPrint("SDL_GL_MakeCurrent failed.");

		//	for(size_t i=0; i<obs.size(); ++i)
		//	{
		//		if(i % 4 == 0)
		//		{
		//			obs[i]->ob_to_world_matrix = Matrix4f::translationMatrix((float)(i / 64), (float)(i % 64), cube_w/2) * Matrix4f::rotationAroundZAxis(cur_time) * 
		//				Matrix4f::uniformScaleMatrix(cube_w) * Matrix4f::translationMatrix(Vec4f(-0.5f));
		//			opengl_engine->updateObjectTransformData(*obs[i]);
		//		}
		//	}

			// Update some objects in random order
			/*for(int i=0; i<1024; ++i)
			{
				int ob_i = rng.nextUInt((uint32)obs.size());

				obs[ob_i]->ob_to_world_matrix = Matrix4f::translationMatrix((float)(ob_i / 64), (float)(ob_i % 64), cube_w/2) * Matrix4f::rotationAroundZAxis(cur_time) * 
					Matrix4f::uniformScaleMatrix(cube_w) * Matrix4f::translationMatrix(Vec4f(-0.5f));
				opengl_engine->updateObjectTransformData(*obs[ob_i]);
			}*/

			if(stats_timer->elapsed() > 1.0)
			{
				last_diagnostics = opengl_engine->getDiagnostics();
				// Update statistics
				fps = num_frames / stats_timer->elapsed();
				stats_timer->reset();
				num_frames = 0;
			}


			// Rotate ob
			/*if(main_test_ob.nonNull())
			{
				main_test_ob->ob_to_world_matrix = Matrix4f::translationMatrix(0, 0, 1) * Matrix4f::rotationAroundZAxis(Maths::pi_2<float>() + (float)timer->elapsed() * 0.4f) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>()) *
					Matrix4f::uniformScaleMatrix(0.7f);
				opengl_engine->updateObjectTransformData(*main_test_ob);
			}*/

			gl_ui->think();


			const Matrix4f z_rot = Matrix4f::rotationAroundZAxis(cam_phi);
			const Matrix4f x_rot = Matrix4f::rotationAroundXAxis(cam_theta - Maths::pi_2<float>());
			const Matrix4f rot = x_rot * z_rot;

			const Matrix4f world_to_camera_space_matrix = rot * Matrix4f::translationMatrix(-cam_pos);

			const float sensor_width = 0.035f;
			const float lens_sensor_dist = 0.025f;//0.03f;
			const float render_aspect_ratio = opengl_engine->getViewPortAspectRatio();


			int gl_w, gl_h;
			SDL_GL_GetDrawableSize(win, &gl_w, &gl_h);
			if(gl_w > 0 && gl_h > 0)
			{
				opengl_engine->setViewportDims(gl_w, gl_h);
				opengl_engine->setMaxDrawDistance(10000.f);
				opengl_engine->setPerspectiveCameraTransform(world_to_camera_space_matrix, sensor_width, lens_sensor_dist, render_aspect_ratio, /*lens shift up=*/0.f, /*lens shift right=*/0.f);
				opengl_engine->setCurrentTime((capture_path.empty() && (bench_num_frames == 0)) ? (float)timer->elapsed() : capture_time);
				opengl_engine->draw();

				total_frames_drawn++;

				if((bench_num_frames > 0) && (total_frames_drawn > capture_after_num_frames))
				{
					for(int s=0; s<OpenGLEngine::NUM_GPU_SECTIONS; ++s)
						bench_section_time_sums[s] += opengl_engine->getLastGPUSectionTime((OpenGLEngine::GPUSection)s);

					// Pass times are only updated when a timer's query result comes back, so a value may be counted for more than one frame.
					const OpenGLEngine::GPUPassTimes t = opengl_engine->getLastGPUPassTimes();
					bench_pass_time_sums.pre_pass        += t.pre_pass;
					bench_pass_time_sums.compute_ssao    += t.compute_ssao;
					bench_pass_time_sums.blur_ssao       += t.blur_ssao;
					bench_pass_time_sums.draw_opaque_obs += t.draw_opaque_obs;
					bench_pass_time_sums.draw_water      += t.draw_water;
					bench_pass_time_sums.total          += t.total;

					bench_frames_done++;
					if(bench_frames_done == bench_num_frames)
					{
						const double scale = 1.0e3 / bench_num_frames; // Mean in ms
						conPrint("BENCH pass pre_pass "        + doubleToStringNDecimalPlaces(bench_pass_time_sums.pre_pass        * scale, 4));
						conPrint("BENCH pass compute_ssao "    + doubleToStringNDecimalPlaces(bench_pass_time_sums.compute_ssao    * scale, 4));
						conPrint("BENCH pass blur_ssao "       + doubleToStringNDecimalPlaces(bench_pass_time_sums.blur_ssao       * scale, 4));
						conPrint("BENCH pass draw_opaque_obs " + doubleToStringNDecimalPlaces(bench_pass_time_sums.draw_opaque_obs * scale, 4));
						conPrint("BENCH pass draw_water "      + doubleToStringNDecimalPlaces(bench_pass_time_sums.draw_water      * scale, 4));
						conPrint("BENCH pass total "         + doubleToStringNDecimalPlaces(bench_pass_time_sums.total           * scale, 4));
						for(int s=0; s<OpenGLEngine::NUM_GPU_SECTIONS; ++s)
							conPrint("BENCH section " + std::string(OpenGLEngine::getGPUSectionName((OpenGLEngine::GPUSection)s)) + " " + doubleToStringNDecimalPlaces(bench_section_time_sums[s] * scale, 4));
						quit = true;
					}
				}

				if(!dump_cloud_env_path.empty() && (total_frames_drawn >= capture_after_num_frames))
				{
					try
					{
						opengl_engine->debugDumpCloudEnvMap(dump_cloud_env_path);
						conPrint("Wrote cloud env map to " + dump_cloud_env_path);
					}
					catch(glare::Exception& e)
					{
						conPrint("Failed to write cloud env map: " + e.what());
					}
					dump_cloud_env_path.clear();
				}

				if(!capture_path.empty() && (total_frames_drawn >= capture_after_num_frames))
				{
					writeScreenshot(capture_path);
					quit = true;
				}
			}


			ImGuiIO& imgui_io = ImGui::GetIO();
		
#if 1
			{
				// Draw ImGUI GUI controls
				ImGui_ImplOpenGL3_NewFrame();
				ImGui_ImplSDL2_NewFrame();
				ImGui::NewFrame();
		
				//ImGui::ShowDemoWindow();
		
				ImGui::SetNextWindowPos(ImVec2(100, 100), ImGuiCond_FirstUseEver);
				ImGui::SetNextWindowSize(ImVec2(600, 900));
				ImGui::Begin("Testbed");

				if(main_test_ob)
				{
					const float cam_to_ob_d2 = cam_pos.getDist2(main_test_ob->aabb_ws.centroid());
					const float recip_dist = _mm_cvtss_f32(_mm_rsqrt_ss(_mm_set_ss(cam_to_ob_d2)));
					//assert(epsEqual(recip_dist, 1 / sqrt(cam_to_ob_d2)));

					const float aabb_ws_longest_len = horizontalMax((main_test_ob->aabb_ws.max_ - main_test_ob->aabb_ws.min_).v);
					const float biased_aabb_len = aabb_ws_longest_len;

					const float proj_len = biased_aabb_len * recip_dist;

					ImGui::Text("proj_len: %1.3f", proj_len);
				}
		
				ImGui::SliderFloat("Bloom strength", &opengl_engine->getCurrentScene()->bloom_strength, 0.f, 1.f, "%.2f");
#if 0 // CLAUDE_TEMP_DISABLE
				ImGui::Checkbox("Six-ray bloom", &opengl_engine->getCurrentScene()->bloom_star_enabled);
				float glare_radius_percent = opengl_engine->getCurrentScene()->bloom_star_radius * 100.f;
				if(ImGui::SliderFloat("Glare radius (% of screen width)", &glare_radius_percent, 1.f, 50.f, "%.1f%%"))
					opengl_engine->getCurrentScene()->bloom_star_radius = glare_radius_percent * 0.01f;
#endif

				bool sundir_changed = false;
				sundir_changed = sundir_changed || ImGui::SliderFloat("sun_theta", &sun_theta, 0.01f, Maths::pi<float>(), "%1.2f", 0);
				sundir_changed = sundir_changed || ImGui::SliderFloat("sun_phi", &sun_phi, 0, Maths::get2Pi<float>(), "%1.2f", 0);
				if(sundir_changed)
				{
					opengl_engine->setSunDir(normalise(Vec4f(std::cos(sun_phi) * sin(sun_theta), std::sin(sun_phi) * sin(sun_theta), cos(sun_theta), 0)));
					opengl_engine->setEnvMapTransform(Matrix3f::rotationMatrix(Vec3f(0,0,1), sun_phi));
				}

				// Volumetric cloud controls.  CloudGPUSettings is uploaded to its uniform buffer every frame, by
				// both drawCloudEnvMap() and doVolumetricCloudPass(), so edits here take effect immediately.
				if(ImGui::CollapsingHeader("Volumetric clouds"))
				{
					OpenGLScene* scene = opengl_engine->getCurrentScene();
					CloudGPUSettings& cloud = scene->cloud_settings;

					ImGui::Checkbox("draw volumetric clouds", &scene->draw_volumetric_clouds);

					ImGui::SeparatorText("Shape");
					ImGui::SliderFloat("bottom_z",             &cloud.bottom_z,             100.f,   4000.f,  "%.0f m");
					ImGui::SliderFloat("top_z",                &cloud.top_z,                200.f,   6000.f,  "%.0f m");
					ImGui::SliderFloat("coverage_bias",        &cloud.coverage_bias,       -0.5f,    1.f,     "%.3f");
					ImGui::SliderFloat("density",              &cloud.density,              0.001f,  0.3f,    "%.4f /m");
					ImGui::SliderFloat("shape_period",         &cloud.shape_period,         1000.f,  30000.f, "%.0f m");
					ImGui::SliderFloat("shape_vertical_scale", &cloud.shape_vertical_scale, 0.05f,   2.f,     "%.2f");
					ImGui::SliderFloat("detail_period",        &cloud.detail_period,        100.f,   4000.f,  "%.0f m");
					ImGui::SliderFloat("wind_speed",           &cloud.wind_speed,           0.f,     100.f,   "%.1f m/s");

					ImGui::SeparatorText("Lighting");
					ImGui::SliderFloat("sun_factor",           &cloud.sun_factor,           0.f,     20.f,    "%.2f");
					ImGui::SliderFloat("ambient_factor",       &cloud.ambient_factor,       0.f,     3.f,     "%.2f");
					ImGui::SliderFloat("ground_albedo",        &cloud.ground_albedo,        0.f,     1.f,     "%.3f");
					ImGui::SliderFloat("powder_dist",          &cloud.powder_dist,          0.f,     500.f,   "%.0f m");
					ImGui::SliderFloat("light_march_dist",     &cloud.light_march_dist,     100.f,   5000.f,  "%.0f m");

					ImGui::SeparatorText("Reflection map debugging");
					const char* const pattern_names[] = { "off (clouds)", "one square per map texel", "direction-space checkerboard",
						"diagonal stripes", "map coords (r = phi, g = theta)" };
					ImGui::Combo("env map test pattern", &opengl_engine->cloud_env_debug_pattern, pattern_names, 5);

					ImGui::SeparatorText("Marching");
					ImGui::SliderFloat("max_march_dist",       &cloud.max_march_dist,       5000.f,  100000.f, "%.0f m");
					ImGui::SliderFloat("detail_fade_dist",     &cloud.detail_fade_dist,     0.f,     40000.f,  "%.0f m");

					// Prints the current values as the initialiser list in CloudGPUSettings, so a setup arrived at
					// by dragging sliders can be pasted straight into OpenGLEngine.h as the new defaults.
					if(ImGui::Button("Print settings as C++ defaults"))
					{
						conPrint(":	bottom_z(" + doubleToStringMaxNDecimalPlaces(cloud.bottom_z, 1) + "f), top_z(" + doubleToStringMaxNDecimalPlaces(cloud.top_z, 1) +
							"f), coverage_bias(" + doubleToStringMaxNDecimalPlaces(cloud.coverage_bias, 3) + "f), density(" + doubleToStringMaxNDecimalPlaces(cloud.density, 4) + "f),");
						conPrint("	shape_period(" + doubleToStringMaxNDecimalPlaces(cloud.shape_period, 1) + "f), detail_period(" + doubleToStringMaxNDecimalPlaces(cloud.detail_period, 1) +
							"f), wind_speed(" + doubleToStringMaxNDecimalPlaces(cloud.wind_speed, 2) + "f), max_march_dist(" + doubleToStringMaxNDecimalPlaces(cloud.max_march_dist, 1) + "f),");
						conPrint("	light_march_dist(" + doubleToStringMaxNDecimalPlaces(cloud.light_march_dist, 1) + "f), sun_factor(" + doubleToStringMaxNDecimalPlaces(cloud.sun_factor, 3) +
							"f), ambient_factor(" + doubleToStringMaxNDecimalPlaces(cloud.ambient_factor, 3) + "f), detail_fade_dist(" + doubleToStringMaxNDecimalPlaces(cloud.detail_fade_dist, 1) + "f),");
						conPrint("	powder_dist(" + doubleToStringMaxNDecimalPlaces(cloud.powder_dist, 1) + "f), ground_albedo(" + doubleToStringMaxNDecimalPlaces(cloud.ground_albedo, 3) +
							"f), shape_vertical_scale(" + doubleToStringMaxNDecimalPlaces(cloud.shape_vertical_scale, 3) + "f), padding2(0.f)");
					}
				}

				bool simpl_changed = false;
				simpl_changed = simpl_changed || ImGui::Checkbox("sloppy_simplify", &sloppy_simplify);
				simpl_changed = simpl_changed || ImGui::SliderFloat("simplification relative err", &simplification_rel_err, 0.0f, 0.1f, "%.4f");
				if(simpl_changed)
				{
					conPrint("===original mesh===");
					conPrint("tris:  " + uInt64ToStringCommaSeparated(orig_batched_mesh->numIndices() / 3));
					conPrint("verts: " + uInt64ToStringCommaSeparated(orig_batched_mesh->numVerts()));

					// Simplify mesh
					const float target_error_rel = simplification_rel_err;
					const float target_error_abs = orig_batched_mesh->aabb_os.longestLength() * target_error_rel;
					const float target_error = sloppy_simplify ? target_error_rel : target_error_abs;
					BatchedMeshRef simplified_mesh = MeshSimplification::buildSimplifiedMesh(*orig_batched_mesh, /*target reduction ratio=*/100000.0f, /*target error=*/target_error, /*sloppy=*/sloppy_simplify);

					conPrint("===simplified mesh===");
					conPrint("tris:  " + uInt64ToStringCommaSeparated(simplified_mesh->numIndices() / 3));
					conPrint("verts: " + uInt64ToStringCommaSeparated(simplified_mesh->numVerts()));

					OpenGLMeshRenderDataRef simplified_mesh_data = GLMeshBuilding::buildBatchedMesh(opengl_engine->vert_buf_allocator.ptr(), simplified_mesh, /*skip opengl calls=*/false);
					if(true)
					{
						if(simplified_ob)
							opengl_engine->removeObject(simplified_ob);

						simplified_ob = new GLObject();
						simplified_ob->mesh_data = simplified_mesh_data;
						simplified_ob->ob_to_world_matrix = Matrix4f::translationMatrix(1, 0, 1) * Matrix4f::rotationAroundZAxis(Maths::pi_2<float>()) * Matrix4f::rotationAroundXAxis(Maths::pi_2<float>()) *
							Matrix4f::uniformScaleMatrix(10.f);
						simplified_ob->materials.resize(simplified_mesh_data->num_materials_referenced);

						opengl_engine->addObject(simplified_ob);
					}
				}
		
				ImGui::Checkbox("use_scatter_shader", &opengl_engine->use_scatter_shader);

				if(ImGui::Checkbox("wireframe", &wireframes))
					opengl_engine->setDrawWireFrames(wireframes);
		
		
				ImGui::TextColored(ImVec4(1,1,0,1), "Stats");
				ImGui::TextUnformatted(("FPS: " + doubleToStringNDecimalPlaces(fps, 1)).c_str());
		
				if(ImGui::CollapsingHeader("Diagnostics"))
				{
					if(diagnostics_timer->elapsed() > 1.0)
					{
						last_diagnostics = opengl_engine->getDiagnostics();
						diagnostics_timer->reset();
					}

					ImGui::TextUnformatted(last_diagnostics.c_str());
				}
			
		
				ImGui::End(); 
		
			
				ImGui::Render();
				ImGui_ImplOpenGL3_RenderDrawData(ImGui::GetDrawData());
			}
#endif

			// Display
			SDL_GL_SwapWindow(win);

			const float dt = (float)time_since_last_frame->elapsed();
			time_since_last_frame->reset();

			const Vec4f forwards = GeometrySampling::dirForSphericalCoords(-cam_phi + Maths::pi_2<float>(), cam_theta);
			const Vec4f right = normalise(crossProduct(forwards, Vec4f(0,0,1,0)));
			const Vec4f up = crossProduct(right, forwards);

			bool imgui_captures_mouse_ev = false;

			// Handle any events
			SDL_Event e;
			while(SDL_PollEvent(&e))
			{
				if(imgui_io.WantCaptureMouse)
				{
					ImGui_ImplSDL2_ProcessEvent(&e); // Pass event onto ImGUI
					continue;
				}

				if(e.type == SDL_QUIT) // "An SDL_QUIT event is generated when the user clicks on the close button of the last existing window" - https://wiki.libsdl.org/SDL_EventType#Remarks
				{
					quit = true;
				}
				else if(e.type == SDL_WINDOWEVENT) // If user closes the window:
				{
					if(e.window.event == SDL_WINDOWEVENT_CLOSE)
					{
						quit = true;
					}
					else if(e.window.event == SDL_WINDOWEVENT_RESIZED || e.window.event == SDL_WINDOWEVENT_SIZE_CHANGED)
					{
						int w, h;
						SDL_GL_GetDrawableSize(win, &w, &h);
						
						opengl_engine->setViewportDims(w, h);

						gl_ui->viewportResized(w, h);
					}
				}
				else if(e.type == SDL_KEYDOWN)
				{
					if(e.key.keysym.sym == SDLK_r)
						reset = true;

					if(e.key.keysym.sym == SDLK_F12)
						writeScreenshot("testbed_screenshot_" + toString(num_key_screenshots_written++) + ".png");

					KeyEvent key_event;
					convertFromSDLKeyEvent(e, key_event);

					if(key_event.key == Key_X && (key_event.modifiers & (uint32)Modifiers::Ctrl)) // Check for cut command
					{
						std::string new_clipboard_contents;
						gl_ui->handleCutEvent(new_clipboard_contents);
						SDL_SetClipboardText(new_clipboard_contents.c_str());
					}
					else if(key_event.key == Key_C && (key_event.modifiers & (uint32)Modifiers::Ctrl)) // Check for copy command
					{
						std::string new_clipboard_contents;
						gl_ui->handleCopyEvent(new_clipboard_contents);
						SDL_SetClipboardText(new_clipboard_contents.c_str());
					}
					else if(key_event.key == Key_V && (key_event.modifiers & (uint32)Modifiers::Ctrl)) // Check for paste command
					{
						TextInputEvent text_input_event;
						char* keyboard_text = SDL_GetClipboardText(); // Caller must call SDL_free() on the returned pointer when done with it
						text_input_event.text = std::string(keyboard_text);
						SDL_free(keyboard_text);

						gl_ui->handleTextInputEvent(text_input_event);
					}
					else
					{
						gl_ui->handleKeyPressedEvent(key_event);
					}
				}
				else if(e.type == SDL_TEXTINPUT)
				{
					TextInputEvent text_input_event;
					convertFromSDLTextInputEvent(e, text_input_event);

					gl_ui->handleTextInputEvent(text_input_event);
				}
				else if(e.type == SDL_MOUSEMOTION)
				{
					if(doing_cam_rotate_mouse_drag && (e.motion.state & SDL_BUTTON_LMASK))
					{
						const float move_scale = 0.005f;
						cam_phi += e.motion.xrel * move_scale;
						cam_theta = myClamp<float>(cam_theta + (float)e.motion.yrel * move_scale, 0.01f, Maths::pi<float>() - 0.01f);
					}

					MouseEvent move_event;
					move_event.cursor_pos = Vec2i(e.motion.x, e.motion.y);
					move_event.gl_coords = GLCoordsForGLWidgetPos(*opengl_engine, Vec2f((float)e.motion.x, (float)e.motion.y));
					move_event.modifiers = convertSDLModifiers(SDL_GetModState());
					move_event.button_state = convertSDLMouseButtonState(e.motion.state);

					gl_ui->handleMouseMoved(move_event);
				}
				else if(e.type == SDL_MOUSEWHEEL)
				{
					const float move_speed = 3.f;
					cam_pos += forwards * (float)e.wheel.y * move_speed;
				}
				else if(e.type == SDL_MOUSEBUTTONDOWN)
				{
					if(!imgui_captures_mouse_ev)
					{
						conPrint("SDL_MOUSEBUTTONDOWN, pos: " + Vec2i(e.button.x, e.button.y).toString() + ", clicks: " + toString(e.button.clicks));

						//SDL_GetMouseState(&mouse_move_origin.x, &mouse_move_origin.y);

						MouseEvent mouse_event;
						mouse_event.cursor_pos = Vec2i(e.button.x, e.button.y);
						mouse_event.gl_coords = GLCoordsForGLWidgetPos(*opengl_engine, Vec2f((float)e.button.x, (float)e.button.y));
						//mouse_event.button = convertSDLMouseButton(e.button.button);
						//mouse_event.modifiers = convertSDLModifiers(SDL_GetModState());

						
						
						if(e.button.clicks == 1) // Single click:
						{
							gl_ui->handleMousePress(mouse_event);
							//SDL_SetRelativeMouseMode(SDL_TRUE);

							if(!mouse_event.accepted)
								doing_cam_rotate_mouse_drag = true;
						}
						else if(e.button.clicks == 2) // Double click:
						{
							conPrint("Double click");
							gl_ui->handleMouseDoubleClick(mouse_event);

							//gui_client->doObjectSelectionTraceForMouseEvent(mouse_event);
						}

						
					}
				}
				else if(e.type == SDL_MOUSEBUTTONUP)
				{
					if(!imgui_captures_mouse_ev)
					{
						// conPrint("SDL_MOUSEBUTTONUP, pos: " + Vec2i(e.button.x, e.button.y).toString() + ", clicks: " + toString(e.button.clicks));

						if(e.button.clicks == 1) // Single click:
						{
							SDL_SetRelativeMouseMode(SDL_FALSE);

							MouseEvent mouse_event;
							mouse_event.cursor_pos = Vec2i(e.button.x, e.button.y);
							mouse_event.gl_coords = GLCoordsForGLWidgetPos(*opengl_engine, Vec2f((float)e.button.x, (float)e.button.y));
							//mouse_event.button = convertSDLMouseButton(e.button.button);
							///mouse_event.modifiers = convertSDLModifiers(SDL_GetModState());
							gl_ui->handleMouseRelease(mouse_event);

							doing_cam_rotate_mouse_drag = false;
						}
					}
				}
			}

			SDL_PumpEvents();

			if(gl_ui->getKeyboardFocusWidget().isNull())
			{
				const uint8* keystate = SDL_GetKeyboardState(NULL);
				const float shift_factor = (keystate[SDL_SCANCODE_LSHIFT] != 0) ? 3.f : 1.f;
				if(keystate[SDL_SCANCODE_LEFT])
					cam_phi -= dt * 0.25f * shift_factor;
				if(keystate[SDL_SCANCODE_RIGHT])
					cam_phi += dt * 0.25f * shift_factor;

				const float move_speed = 4.f * shift_factor;
				if(keystate[SDL_SCANCODE_W])
					cam_pos += forwards * dt * move_speed;
				if(keystate[SDL_SCANCODE_S])
					cam_pos -= forwards * dt * move_speed;
				if(keystate[SDL_SCANCODE_A])
					cam_pos -= right * dt * move_speed;
				if(keystate[SDL_SCANCODE_D])
					cam_pos += right * dt * move_speed;
			}

			num_frames++;
}
