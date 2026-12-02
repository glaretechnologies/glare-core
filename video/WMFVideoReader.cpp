/*=====================================================================
WMFVideoReader.cpp
-------------------
Copyright Glare Technologies Limited 2021 -
=====================================================================*/
#include "WMFVideoReader.h"


#ifdef _WIN32


#include "WMFVideoReaderCallback.h"
#include "../graphics/ImageMap.h"
#include "../graphics/PNGDecoder.h"
#include "../direct3d/Direct3DUtils.h"
#include "../opengl/WGL.h"
#include "../opengl/OpenGLTexture.h"
#include "../utils/Exception.h"
#include "../utils/Timer.h"
#include "../utils/StringUtils.h"
#include "../utils/ConPrint.h"
#include "../utils/IncludeWindows.h"
#include "../utils/PlatformUtils.h"
#include "../utils/ComObHandle.h"
#include "../utils/Lock.h"
#include <tracy/Tracy.hpp>
#include <mfidl.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfreadwrite.h>
#include <d3d11.h>
#include <d3d11_4.h>


/*
WMFVideoReader stuttering in Substrata
======================================
Stutters with DO_VIDEO_TEXTURE_DISPLAY = false in substrata\gui_client\AnimatedTextureManager.cpp
Stutters with DO_VIDEO_TEXTURE_DISPLAY = false in substrata\gui_client\AnimatedTextureManager.cpp and COPY_D3D_TEXTURES = false below.

stutters with the above and MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING = FALSE

with DO_VIDEO_TEXTURE_DISPLAY = false in substrata\gui_client\AnimatedTextureManager.cpp and COPY_D3D_TEXTURES = false below, and with GPU_DECODE = false: 
	no stutter


So WMF for video decoding seems to intrinsically cause stutters in GPU rendering in the same process.

Claude suggests using libavformat and libavcodec from FFmpeg to parse and extract compressed video data, and decoding the extracted video data with DirectX Video Acceleration (DXVA).
This is what Chromium does apparently.

*/
static const bool GPU_DECODE = true;


static const bool COPY_D3D_TEXTURES = true;


// Some code adapted from https://docs.microsoft.com/en-us/windows/win32/medfound/processing-media-data-with-the-source-reader
// also
// https://stackoverflow.com/questions/40913196/how-to-properly-use-a-hardware-accelerated-media-foundation-source-reader-to-dec


// Returns true if COM inited, or false if we got RPC_E_CHANGED_MODE, in which case COM is fine to use but shutdownCOM shouldn't be called.
bool WMFVideoReader::initialiseCOM()
{
	ZoneScoped; // Tracy profiler

	HRESULT hr = CoInitializeEx(0, COINIT_MULTITHREADED);
	if(hr == RPC_E_CHANGED_MODE)
	{ 
		// COM has already been initialised in some other mode.
		// This is alright, but we don't want to call CoUninitialize in this case.
		return false;
	}
	else
	{
		if(!SUCCEEDED(hr))
			throw glare::Exception("COM init failure: " + PlatformUtils::COMErrorString(hr));

		return true;
	}
}


void WMFVideoReader::shutdownCOM()
{
	CoUninitialize();
}


void WMFVideoReader::initialiseWMF()
{
	ZoneScoped; // Tracy profiler

	// Initialize the Media Foundation platform.
	HRESULT hr = MFStartup(MF_VERSION);
	if(!SUCCEEDED(hr))
		throw glare::Exception("MFStartup failed: " + PlatformUtils::COMErrorString(hr));
}


void WMFVideoReader::shutdownWMF()
{
	ZoneScoped; // Tracy profiler

	MFShutdown();
}


WMFSampleInfo::WMFSampleInfo() : SampleInfo(), media_buffer_locked(false) {}
WMFSampleInfo::~WMFSampleInfo()
{
	if(buffer2d.ptr)
	{
		HRESULT hres = buffer2d->Unlock2D(); // NOTE: am assuming we were using IMF2DBuffer interface.
		if(FAILED(hres))
			conPrint("Warning: buffer2d->Unlock2D() failed: " + PlatformUtils::COMErrorString(hres));
	}

	if(media_buffer_locked)
	{
		HRESULT hres = media_buffer->Unlock();
		if(FAILED(hres))
			conPrint("Warning: media_buffer->Unlock() failed: " + PlatformUtils::COMErrorString(hres));
	}

	assert(!COPY_D3D_TEXTURES || texture_pool.nonNull());
	if(texture_pool.nonNull())
	{
		if(d3d_tex.ptr)
		{
			// Remove from used textures, add to free textures
			Lock lock(texture_pool->mutex);
			const size_t num_erased = texture_pool->used_textures.erase(d3d_tex.ptr);
			if(num_erased > 0)
				texture_pool->free_textures.push_back(d3d_tex.ptr);
		}
	}
}


//-----------------------------------------------------------------------------
// CorrectAspectRatio
//
// Converts a rectangle from the source's pixel aspect ratio (PAR) to 1:1 PAR.
// Returns the corrected rectangle.
//
// For example, a 720 x 486 rect with a PAR of 9:10, when converted to 1x1 PAR,  
// is stretched to 720 x 540. 
//-----------------------------------------------------------------------------
static RECT CorrectAspectRatio(const RECT& src, const MFRatio& srcPAR)
{
	// Start with a rectangle the same size as src, but offset to the origin (0,0).
	RECT rc ={ 0, 0, src.right - src.left, src.bottom - src.top };

	if((srcPAR.Numerator != 1) || (srcPAR.Denominator != 1))
	{
		// Correct for the source's PAR.

		if(srcPAR.Numerator > srcPAR.Denominator)
		{
			// The source has "wide" pixels, so stretch the width.
			rc.right = MulDiv(rc.right, srcPAR.Numerator, srcPAR.Denominator);
		}
		else if(srcPAR.Numerator < srcPAR.Denominator)
		{
			// The source has "tall" pixels, so stretch the height.
			rc.bottom = MulDiv(rc.bottom, srcPAR.Denominator, srcPAR.Numerator);
		}
		// else: PAR is 1:1, which is a no-op.
	}
	return rc;
}


//-------------------------------------------------------------------
// GetVideoFormat
// 
// Gets format information for the video stream.
//
// iStream: Stream index.
// pFormat: Receives the format information.

// NOTE: From https://github.com/microsoft/Windows-classic-samples/blob/master/Samples/Win7Samples/multimedia/mediafoundation/VideoThumbnail/Thumbnail.cpp
//-------------------------------------------------------------------
static FormatInfo GetVideoFormat(IMFSourceReader* pReader)
{
	FormatInfo format;

	MFRatio par = { 0 , 0 }; // pixel aspect ratio
	//GUID subtype = { 0 };

	ComObHandle<IMFMediaType> pType;

	// Get the media type from the stream.
	HRESULT hr = pReader->GetCurrentMediaType(
		(DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
		&pType.ptr
	);
	if(FAILED(hr))
		throw glare::Exception("GetCurrentMediaType failed: " + PlatformUtils::COMErrorString(hr));

	// Make sure it is a video format.
	/*hr = pType->GetGUID(MF_MT_SUBTYPE, &subtype);
	if(subtype != MFVideoFormat_RGB32)
	{
		hr = E_UNEXPECTED;
		goto done;
	}*/

	// Get the width and height
	UINT32 width = 0, height = 0;
	hr = MFGetAttributeSize(pType.ptr, MF_MT_FRAME_SIZE, &width, &height);
	if(FAILED(hr))
		throw glare::Exception("MFGetAttributeSize failed: " + PlatformUtils::COMErrorString(hr));

	// Get the stride to find out if the bitmap is top-down or bottom-up.
	LONG lStride = 0;
	lStride = (LONG)MFGetAttributeUINT32(pType.ptr, MF_MT_DEFAULT_STRIDE, 1);

	format.top_down = lStride > 0;
	format.stride_B = abs(lStride);

	// Get the pixel aspect ratio. (This value might not be set.)
	hr = MFGetAttributeRatio(pType.ptr, MF_MT_PIXEL_ASPECT_RATIO, (UINT32*)&par.Numerator, (UINT32*)&par.Denominator);
	if(SUCCEEDED(hr) && (par.Denominator != par.Numerator))
	{
		RECT rcSrc = { 0, 0, (LONG)width, (LONG)height };
		format.rcPicture = CorrectAspectRatio(rcSrc, par);
	}
	else
	{
		// Either the PAR is not set (assume 1:1), or the PAR is set to 1:1.
		SetRect(&format.rcPicture, 0, 0, width, height);
	}

	format.im_width = width;
	format.im_height = height;
	//format.internal_width = width;

	// Work out how the YUV in the frames should be converted to RGB.  Media Foundation fills these in from the stream's colour information when it
	// has any; when it doesn't, fall back on the usual convention of BT.709 for HD and BT.601 for anything smaller.
	const UINT32 transfer_matrix = MFGetAttributeUINT32(pType.ptr, MF_MT_YUV_MATRIX, (UINT32)MFVideoTransferMatrix_Unknown);
	if(transfer_matrix == MFVideoTransferMatrix_BT709)
		format.bt_709 = true;
	else if((transfer_matrix == MFVideoTransferMatrix_BT601) || (transfer_matrix == MFVideoTransferMatrix_SMPTE240M))
		format.bt_709 = false;
	else
		format.bt_709 = height > 576;

	// Video is nearly always 16-235; 0-255 has to be said explicitly.
	const UINT32 nominal_range = MFGetAttributeUINT32(pType.ptr, MF_MT_VIDEO_NOMINAL_RANGE, (UINT32)MFNominalRange_Unknown);
	format.full_range = nominal_range == MFNominalRange_0_255;

	return format;
}


static inline void throwOnError(HRESULT hres)
{
	if(FAILED(hres))
		throw glare::Exception("Error: " + PlatformUtils::COMErrorString(hres));
}


static void configureVideoDecoder(IMFSourceReader* pReader, DWORD dwStreamIndex, FormatInfo& format_out)
{
	ZoneScoped; // Tracy profiler

	// Find the native format of the stream.
	ComObHandle<IMFMediaType> pNativeType;
	HRESULT hr = pReader->GetNativeMediaType(dwStreamIndex, 0, &pNativeType.ptr);
	if(FAILED(hr))
		throw glare::Exception("GetNativeMediaType failed: " + PlatformUtils::COMErrorString(hr));

	GUID majorType, subtype;

	// Find the major type.
	hr = pNativeType->GetGUID(MF_MT_MAJOR_TYPE, &majorType);
	if(FAILED(hr))
		throw glare::Exception("GetGUID failed: " + PlatformUtils::COMErrorString(hr));

	// Find the sub type.
	hr = pNativeType->GetGUID(MF_MT_SUBTYPE, &subtype);
	if(FAILED(hr))
		throw glare::Exception("GetGUID failed: " + PlatformUtils::COMErrorString(hr));

	// Define the output type.
	ComObHandle<IMFMediaType> pType;
	hr = MFCreateMediaType(&pType.ptr);
	if(FAILED(hr))
		throw glare::Exception("MFCreateMediaType failed: " + PlatformUtils::COMErrorString(hr));

	hr = pType->SetGUID(MF_MT_MAJOR_TYPE, majorType);
	if(FAILED(hr))
		throw glare::Exception("SetGUID failed: " + PlatformUtils::COMErrorString(hr));

	// Select a subtype.
	if(majorType == MFMediaType_Video)
	{
		// NV12 is what the hardware decoder produces natively, and it's 1.5 bytes per pixel rather than the 4 of MFVideoFormat_RGB32.  Asking for
		// RGB32 makes Media Foundation insert a video processor to convert every frame, and makes each output surface 2.7x larger.  Allocating those
		// surfaces at playback start is what stalls rendering, and the cost scales with their total size.
		// The consumer has to do the YUV to RGB conversion itself now.
		subtype = MFVideoFormat_NV12;
	}
	else
	{
		throw glare::Exception("Unrecognized type");
	}

	//pType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB8);
	//handle_result(pType->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32));
//	handle_result(pType->SetUINT32(MF_MT_ALL_SAMPLES_INDEPENDENT, TRUE)); // Specifies whether each sample is independent. Set to TRUE for uncompressed formats.
	//pType->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
	//pType->SetUINT32(MF_MT_FRAME_SIZE, 1920 * 1080 * 3);

	hr = pType->SetGUID(MF_MT_SUBTYPE, subtype);
	if(FAILED(hr))
		throw glare::Exception("SetGUID failed: " + PlatformUtils::COMErrorString(hr));
	
	// Set the uncompressed format.  NOTE: this call builds the decoder topology (loads the hardware decoder MFT and video processor), can be slow.
	{
		ZoneScopedN("SetCurrentMediaType"); // Tracy profiler
		hr = pReader->SetCurrentMediaType(dwStreamIndex, NULL, pType.ptr);
		if(FAILED(hr))
			throw glare::Exception("SetCurrentMediaType failed: " + PlatformUtils::COMErrorString(hr));
	}

	format_out = GetVideoFormat(pReader);

	// The rotation is set by the media source on the native type.
	format_out.rotation_degrees = MFGetAttributeUINT32(pNativeType.ptr, MF_MT_VIDEO_ROTATION, (UINT32)MFVideoRotationFormat_0);
}


// Adapted from https://github.com/microsoft/Windows-classic-samples/blob/master/Samples/Win7Samples/multimedia/mediafoundation/AudioClip/main.cpp
static void configureAudioStream(IMFSourceReader *pReader, DWORD dwStreamIndex, FormatInfo& format_out)
{
	ZoneScoped; // Tracy profiler

	// Create a partial media type that specifies uncompressed PCM audio.
	ComObHandle<IMFMediaType> partial_type;
	HRESULT hr = MFCreateMediaType(&partial_type.ptr);
	if(FAILED(hr))
		throw glare::Exception("MFCreateMediaType failed: " + PlatformUtils::COMErrorString(hr));

	hr = partial_type->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
	if(FAILED(hr))
		throw glare::Exception("SetGUID failed: " + PlatformUtils::COMErrorString(hr));

	hr = partial_type->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
	if(FAILED(hr))
		throw glare::Exception("SetGUID failed: " + PlatformUtils::COMErrorString(hr));

	// Set this type on the source reader. The source reader will
	// load the necessary decoder.
	hr = pReader->SetCurrentMediaType(dwStreamIndex, /*reserved=*/NULL, partial_type.ptr);
	if(FAILED(hr))
		throw glare::Exception("SetCurrentMediaType failed: " + PlatformUtils::COMErrorString(hr));
	

	// Get the complete uncompressed format.
	ComObHandle<IMFMediaType> uncompressed_audio_type;
	hr = pReader->GetCurrentMediaType(dwStreamIndex, &uncompressed_audio_type.ptr);
	if(FAILED(hr))
		throw glare::Exception("GetCurrentMediaType failed: " + PlatformUtils::COMErrorString(hr));

	/*GUID val;
	hr = uncompressed_audio_type->GetGUID(MF_MT_MAJOR_TYPE, &val);
	throwOnError(hr);
	hr = uncompressed_audio_type->GetGUID(MF_MT_SUBTYPE, &val);
	throwOnError(hr);*/

	hr = uncompressed_audio_type->GetUINT32(MF_MT_AUDIO_NUM_CHANNELS, &format_out.num_channels);
	throwOnError(hr);
	hr = uncompressed_audio_type->GetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, &format_out.bits_per_sample);
	throwOnError(hr);
	hr = uncompressed_audio_type->GetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, &format_out.sample_rate_hz);
	throwOnError(hr);

	// Ensure the stream is selected.
	hr = pReader->SetStreamSelection(dwStreamIndex, TRUE);
	if(FAILED(hr))
		throw glare::Exception("SetGUID failed: " + PlatformUtils::COMErrorString(hr));
}


static bool isStreamValid(ComObHandle<IMFSourceReader>& reader, DWORD stream_index)
{
	ComObHandle<IMFMediaType> media_type;
	HRESULT hr = reader->GetCurrentMediaType(/*stream index=*/stream_index, &media_type.ptr);
	return !FAILED(hr);
}


static bool isStreamVideo(ComObHandle<IMFSourceReader>& reader, DWORD stream_index)
{
	ComObHandle<IMFMediaType> media_type;
	HRESULT hr = reader->GetCurrentMediaType(/*stream index=*/stream_index, &media_type.ptr);
	if(FAILED(hr))
	{
		return true; // This might not be a valid stream. Just return true.
	}
	else
	{
		// Get the major type.
		GUID major_type;
		hr = media_type->GetGUID(MF_MT_MAJOR_TYPE, &major_type);
		if(FAILED(hr))
			throw glare::Exception("GetGUID failed: " + PlatformUtils::COMErrorString(hr));

		if(major_type == MFMediaType_Audio)
			return false;
		else if(major_type == MFMediaType_Video)
			return true;
		else
		{
			// Some other stream type, e.g. MFMediaType_Binary for timed metadata tracks in iPhone videos.
			// Deselect it so we don't receive samples from it.
			reader->SetStreamSelection(stream_index, FALSE);
			return false;
		}
	}
}


WMFVideoReader::WMFVideoReader(bool read_from_video_device_, bool just_read_audio_, const std::string& URL, bool async_mode_, IMFDXGIDeviceManager* dx_device_manager, bool decode_to_d3d_tex_)
:	read_from_video_device(read_from_video_device_),
	just_read_audio(just_read_audio_),
	async_mode(async_mode_),
	com_reader_callback(NULL),
	decode_to_d3d_tex(decode_to_d3d_tex_),
	frame_info_allocator(new glare::PoolAllocator(/*ob alloc size=*/sizeof(WMFSampleInfo), /*alignment=*/16, /*block capacity=*/16))
{
	ZoneScoped; // Tracy profiler

	HRESULT hr;

	//Timer timer;

	ComObHandle<IMFAttributes> pAttributes;
	hr = MFCreateAttributes(&pAttributes.ptr, 1);
	if(!SUCCEEDED(hr))
		throw glare::Exception("COM init failure: " + PlatformUtils::COMErrorString(hr));

	if(!just_read_audio)
	{
		if(GPU_DECODE)
		{
			throwOnError(pAttributes.ptr->SetUnknown(MF_SOURCE_READER_D3D_MANAGER, dx_device_manager));
			throwOnError(pAttributes->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, TRUE));
			throwOnError(pAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE));
		}
		else
		{
			throwOnError(pAttributes->SetUINT32(MF_SOURCE_READER_ENABLE_VIDEO_PROCESSING, TRUE));
		}
	}

	if(async_mode)
	{
		this->com_reader_callback = new WMFVideoReaderCallback();
		this->com_reader_callback->AddRef();
		this->com_reader_callback->video_reader = this;
		this->com_reader_callback->to_vid_reader_queue = &from_com_reader_callback_queue;
		
		throwOnError(pAttributes->SetUnknown(MF_SOURCE_READER_ASYNC_CALLBACK, this->com_reader_callback));
	}

	if(read_from_video_device)
	{
		// Source type: video capture devices
		hr = pAttributes->SetGUID(
			MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE, 
			MF_DEVSOURCE_ATTRIBUTE_SOURCE_TYPE_VIDCAP_GUID
		);
		if(!SUCCEEDED(hr))
			throw glare::Exception("failure: " + PlatformUtils::COMErrorString(hr));

		// Enumerate devices.
		UINT32 count;
		IMFActivate **ppDevices = NULL;
		hr = MFEnumDeviceSources(pAttributes.ptr, &ppDevices, &count);
		if(!SUCCEEDED(hr))
			throw glare::Exception("failure: " + PlatformUtils::COMErrorString(hr));

		if(count == 0)
			throw glare::Exception("No video devices, cannot read from video device");

		// Create the media source object.
		IMFMediaSource* media_source = NULL;
		hr = ppDevices[0]->ActivateObject(IID_PPV_ARGS(&media_source));
		if(!SUCCEEDED(hr))
			throw glare::Exception("failure: " + PlatformUtils::COMErrorString(hr));

		hr = MFCreateSourceReaderFromMediaSource(
			media_source,
			pAttributes.ptr,
			&this->reader.ptr);

		if(!SUCCEEDED(hr))
			throw glare::Exception("MFCreateSourceReaderFromMediaSource failed: " + PlatformUtils::COMErrorString(hr));
	}
	else
	{
		// Set thread priority.  NOTE: doesn't fix stuttering issue.
		/*hr = pAttributes->SetString(MF_READWRITE_MMCSS_CLASS_AUDIO, L"Games");
		if(!SUCCEEDED(hr))
			throw glare::Exception("failure: " + PlatformUtils::COMErrorString(hr));
		hr = pAttributes->SetUINT32(MF_READWRITE_MMCSS_PRIORITY_AUDIO, 1);
		if(!SUCCEEDED(hr))
			throw glare::Exception("failure: " + PlatformUtils::COMErrorString(hr));*/

		// Create the source reader.
		//Timer timer2;
		{
			ZoneScopedN("MFCreateSourceReaderFromURL"); // Tracy profiler
			hr = MFCreateSourceReaderFromURL(StringUtils::UTF8ToPlatformUnicodeEncoding(URL).c_str(), pAttributes.ptr, &this->reader.ptr);
			if(!SUCCEEDED(hr))
				throw glare::Exception("MFCreateSourceReaderFromURL failed for URL '" + URL + "': " + PlatformUtils::COMErrorString(hr));
		}
		//conPrint("MFCreateSourceReaderFromURL took " + timer2.elapsedString());
	}

	try
	{
		if(!just_read_audio)
			configureVideoDecoder(this->reader.ptr, (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, this->current_format);
	}
	catch(glare::Exception& e)
	{
		throw glare::Exception("Error while configuring video stream: " + e.what());
	}

	const bool have_audio_stream = isStreamValid(this->reader, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM);
	if(have_audio_stream)
	{
		try
		{
			configureAudioStream(this->reader.ptr, (DWORD)MF_SOURCE_READER_FIRST_AUDIO_STREAM, this->current_format);
		}
		catch(glare::Exception& e)
		{
			throw glare::Exception("Error while configuring audio stream: " + e.what());
		}
	}

	// Work out what streams we have on various indices
	// Stream indices are contiguous from 0, GetStreamSelection returns MF_E_INVALIDSTREAMNUMBER past the last stream.
	for(DWORD i=0; ; ++i)
	{
		BOOL selected;
		hr = reader->GetStreamSelection(i, &selected);
		if(hr == MF_E_INVALIDSTREAMNUMBER)
			break;
		throwOnError(hr);

		stream_is_video.push_back(isStreamVideo(this->reader, i));
	}


	//NOTE: this code seems to have no effect
	// https://github.com/sipsorcery/mediafoundationsamples/blob/master/MFVideoEVR/MFVideoEVR.cpp
#if 0
	ComObHandle<IMFMediaType> media_type;
	hr = reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &media_type.ptr);
	throwOnError(hr);

	//ComObHandle<IMFDXGIDeviceManager> device_manger;
	// https://docs.microsoft.com/en-us/windows/win32/api/mfidl/nn-mfidl-imfvideosampleallocatorex
	//TEMP NEW:
	ComObHandle<IMFVideoSampleAllocatorEx> sample_allocator;
	hr = MFCreateVideoSampleAllocatorEx(IID_IMFVideoSampleAllocatorEx, (void**)&sample_allocator.ptr);
	throwOnError(hr);
	hr = sample_allocator->SetDirectXManager(dev_manager.ptr);
	throwOnError(hr);

	{
		ComObHandle<IMFAttributes> attributes;
		MFCreateAttributes(&attributes.ptr, 1);
		throwOnError(hr);
		hr = attributes->SetUINT32(MF_SA_D3D11_USAGE, D3D11_USAGE_DEFAULT); // NOTE: this right? (https://docs.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_usage)
		throwOnError(hr);
		hr = attributes->SetUINT32(MF_SA_D3D11_BINDFLAGS, 0/*D3D11_BIND_DECODER*/); // NOTE: this right? (https://docs.microsoft.com/en-us/windows/win32/api/d3d11/ne-d3d11-d3d11_bind_flag)
		throwOnError(hr);

		hr = sample_allocator->InitializeSampleAllocatorEx(
			2, // cInitialSamples
			2, // cMaximumSamples
			attributes.ptr,
			media_type.ptr
		);
		throwOnError(hr);

		//ComObHandle<IMFSample> video_sample;
		hr = sample_allocator->AllocateSample(&d3d_sample.ptr);
		throwOnError(hr);
	}
#endif
	
	if(COPY_D3D_TEXTURES)
		texture_pool = new TexturePool();

	//conPrint("Rest of init took " + timer.elapsedString());
}


WMFVideoReader::~WMFVideoReader()
{
	ZoneScoped; // Tracy profiler

	//Timer timer;

	// Flush all remaining sample reads in progress.  "The Flush method discards all queued samples and cancels all pending sample requests." - 
	// https://docs.microsoft.com/en-us/windows/win32/api/mfreadwrite/nf-mfreadwrite-imfsourcereader-flush
	reader->Flush((DWORD)MF_SOURCE_READER_ALL_STREAMS);
	if(com_reader_callback)
	{
		//conPrint("Waiting for flush");
		// Wait until the flush even has been received by the callback
		int x;
		from_com_reader_callback_queue.dequeue(x);

		//conPrint("Finished waiting for flush. elapsed: " + timer.elapsedString());

		com_reader_callback->video_reader = NULL; // null out pointer to this object.
		this->com_reader_callback->Release();
	}

	reader.release();

	// Release textures in texture pool
	if(COPY_D3D_TEXTURES)
	{
		for(auto it : texture_pool->used_textures)
			it->Release();
		for(auto it : texture_pool->free_textures)
			it->Release();
	}

	//conPrint("Shutting down WMFVideoReader took " + timer.elapsedString());
}


double WMFVideoReader::getSourceDuration() const
{
	ZoneScoped; // Tracy profiler

	if(reader.ptr)
	{
		PROPVARIANT prop;
		PropVariantInit(&prop);
		const HRESULT hr = reader.ptr->GetPresentationAttribute((DWORD)MF_SOURCE_READER_MEDIASOURCE, MF_PD_DURATION, &prop);
		if(!SUCCEEDED(hr))
			throw glare::Exception("Failed to get source length: " + PlatformUtils::COMErrorString(hr));
		PropVariantClear(&prop);
		return prop.uhVal.QuadPart * 1.0e-7; // MF_PD_DURATION returns a value in 100ns units.
	}
	else
		return 0;
}


void WMFVideoReader::startReadingNextSample()
{
	assert(async_mode);
	ZoneScoped; // Tracy profiler

	if(reader.ptr)
	{
		num_pending_reads++;

		// We are using asynchronous mode, so set all out parameters to NULL: https://docs.microsoft.com/en-us/windows/win32/api/mfreadwrite/nf-mfreadwrite-imfsourcereader-readsample
		HRESULT hr = reader->ReadSample(
			(DWORD)MF_SOURCE_READER_ANY_STREAM, // "Get the next available sample, regardless of which stream."
			0,    // dwControlFlags
			NULL, // pdwActualStreamIndex
			NULL, // pdwStreamFlags
			NULL, // pllTimestamp
			NULL  // ppSample
		);
		if(!SUCCEEDED(hr))
			throw glare::Exception("ReadSample failed: " + PlatformUtils::COMErrorString(hr));
	}
}


Reference<SampleInfo> WMFVideoReader::getAndLockNextSample(bool just_get_vid_sample)
{
	assert(!async_mode);
	ZoneScoped; // Tracy profiler

	ComObHandle<IMFSample> cur_sample;

	DWORD streamIndex, flags;
	LONGLONG llTimeStamp;
	HRESULT hr;
	hr = reader->ReadSample(
		just_get_vid_sample ? (DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM : (DWORD)MF_SOURCE_READER_ANY_STREAM,    // Stream index.
		0,                              // Flags.
		&streamIndex,                   // Receives the actual stream index. 
		&flags,                         // Receives status flags.
		&llTimeStamp,                   // Receives the time stamp. ( in 100-nanosecond units.)
		&cur_sample.ptr                 // Receives the sample or NULL.
	);
	if(FAILED(hr))
		throw glare::Exception("ReadSample failed: " + PlatformUtils::COMErrorString(hr));
	if(streamIndex >= stream_is_video.size())
	{
		conPrint("Error, got invalid streamIndex " + toString((uint64)streamIndex));
		return NULL;
	}
	const bool is_vid = stream_is_video[streamIndex];
	if(is_vid)
	{
		if(flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
		{
			// The current media has type changed for one or more streams.
			// This seems to happen e.g. when the video widths and heights are padded to a multiple of 16 for h264.

			// Get the media type from the stream.
			ComObHandle<IMFMediaType> media_type;
			hr = reader->GetCurrentMediaType(
				(DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
				&media_type.ptr
			);
			if(FAILED(hr))
				throw glare::Exception("GetCurrentMediaType failed: " + PlatformUtils::COMErrorString(hr));

			// Get the width and height
			UINT32 width = 0, height = 0;
			hr = MFGetAttributeSize(media_type.ptr, MF_MT_FRAME_SIZE, &width, &height);
			if(FAILED(hr))
				throw glare::Exception("MFGetAttributeSize failed: " + PlatformUtils::COMErrorString(hr));

			current_format.im_width = width;
			//stride_B_out = (size_t)format.internal_width * 4; // NOTE: should use result of MF_MT_DEFAULT_STRIDE instead? 

			// Get the stride to find out if the bitmap is top-down or bottom-up.
			LONG lStride = 0;
			lStride = (LONG)MFGetAttributeUINT32(media_type.ptr, MF_MT_DEFAULT_STRIDE, 1);

			current_format.top_down = lStride > 0; // lStride may be negative to indicate a bottom-up image.
			current_format.stride_B = abs(lStride);
		}

		if(flags & MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED) // "The native format has changed for one or more streams. The native format is the format delivered by the media source before any decoders are inserted."
		{
			// The format changed. Reconfigure the decoder.
			configureVideoDecoder(this->reader.ptr, streamIndex, current_format);
		}

		//conPrint("Read sample from stream " + toString((uint64)streamIndex) + " with timestamp " + toString(frame_info.frame_time) + " s");

		if(cur_sample.ptr) // May be NULL at end of stream.
		{
			LONGLONG sample_duration; // Duration of the sample, in 100-nanosecond units.
			hr = cur_sample->GetSampleDuration(&sample_duration);
			if(FAILED(hr))
				throw glare::Exception("GetSampleDuration failed: " + PlatformUtils::COMErrorString(hr));

			Reference<WMFSampleInfo> frame_info = allocWMFSampleInfo();
			frame_info->frame_time = llTimeStamp * 1.0e-7; // Timestamp is in 100 ns units, convert to s.
			frame_info->frame_duration = sample_duration * 1.0e-7;
			frame_info->width  = current_format.im_width;
			frame_info->height = current_format.im_height;
			frame_info->top_down = current_format.top_down;

			ComObHandle<IMFMediaBuffer> buffer_ob;
			hr = cur_sample->ConvertToContiguousBuffer(&buffer_ob.ptr); // Receives a pointer to the IMFMediaBuffer interface. The caller must release the interface.
			if(hr != S_OK) 
				throw glare::Exception("ConvertToContiguousBuffer failed: " + PlatformUtils::COMErrorString(hr));

			if(decode_to_d3d_tex)
			{
				ComObHandle<IMFDXGIBuffer> dx_buffer;
				if(!buffer_ob.queryInterface<IMFDXGIBuffer>(dx_buffer))
					throw glare::Exception("Failed to get IMFDXGIBuffer");
		
				hr = dx_buffer->GetResource(__uuidof(ID3D11Texture2D), (void**)(&frame_info->d3d_tex.ptr)); // Receives a pointer to the interface. The caller must release the interface.
				throwOnError(hr);
			}
			else
			{
				if(true) // If use IMF2DBuffer interface:
				{
					if(!buffer_ob.queryInterface(frame_info->buffer2d))
						throw glare::Exception("failed to get IMF2DBuffer interface");
			
					BYTE* scanline0;
					LONG pitch;
					hr = frame_info->buffer2d->Lock2D(&scanline0, &pitch);
					if(FAILED(hr))
						throw glare::Exception("Error: " + PlatformUtils::COMErrorString(hr));
			
					frame_info->frame_buffer = scanline0;
					frame_info->top_down = pitch > 0;
					frame_info->stride_B = abs(pitch);
					//frame_info->media_buffer = (void*)buffer_ob.ptr;
				}
				else
				{
					BYTE* buffer;
					DWORD cur_len;
					hr = buffer_ob->Lock(&buffer, /*max-len=*/NULL, &cur_len);
					if(FAILED(hr))
						throw glare::Exception("Lock failed: " + PlatformUtils::COMErrorString(hr));
			
					frame_info->frame_buffer = buffer;
					frame_info->stride_B = current_format.stride_B;
				}
			}
			return frame_info;
		}
		else
		{
			return NULL;
		}
	}
	else // else if !is_vid:
	{
		//conPrint("got audio sample");

		if(flags & MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)
		{
			// The format changed. Reconfigure the decoder.
			configureAudioStream(this->reader.ptr, streamIndex, current_format);
		}

		ComObHandle<IMFMediaBuffer> media_buffer;

		if(cur_sample.ptr) // May be NULL at end of stream.
		{
			LONGLONG sample_time; // Presentation time of the sample, in 100-nanosecond units.
			hr = cur_sample.ptr->GetSampleTime(&sample_time);
			if(FAILED(hr))
				throw glare::Exception("GetSampleTime failed: " + PlatformUtils::COMErrorString(hr));

			LONGLONG sample_duration; // Duration of the sample, in 100-nanosecond units.
			hr = cur_sample.ptr->GetSampleDuration(&sample_duration);
			if(FAILED(hr))
				throw glare::Exception("GetSampleDuration failed: " + PlatformUtils::COMErrorString(hr));

			hr = cur_sample.ptr->ConvertToContiguousBuffer(&media_buffer.ptr); // Receives a pointer to the IMFMediaBuffer interface. The caller must release the interface.
			if(hr != S_OK) 
				throw glare::Exception("ConvertToContiguousBuffer failed: " + PlatformUtils::COMErrorString(hr));

			// Lock buffer
			BYTE* buffer;
			DWORD cur_len; // Receives the length of the valid data in the buffer, in bytes
			hr = media_buffer->Lock(&buffer, /*max-len=*/NULL, &cur_len);
			if(FAILED(hr))
				throw glare::Exception("Lock failed: " + PlatformUtils::COMErrorString(hr));

			Reference<WMFSampleInfo> frame_info = allocWMFSampleInfo();
			frame_info->is_audio = true;
			frame_info->num_channels    = current_format.num_channels;
			frame_info->sample_rate_hz  = current_format.sample_rate_hz;
			frame_info->bits_per_sample = current_format.bits_per_sample;
			frame_info->frame_time     = sample_time * 1.0e-7;
			frame_info->frame_duration = sample_duration * 1.0e-7;
			frame_info->frame_buffer = buffer;
			frame_info->buffer_len_B = cur_len;
			frame_info->media_buffer_locked = true;
			frame_info->media_buffer = media_buffer;

			return frame_info;
		}
		else
		{
			return NULL;
		}
	}

	/*if(flags & MF_SOURCE_READERF_ENDOFSTREAM)
	{
		wprintf(L"\tEnd of stream\n");
	}
	if(flags & MF_SOURCE_READERF_NEWSTREAM)
	{
		wprintf(L"\tNew stream\n");
	}
	if(flags & MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)
	{
		wprintf(L"\tNative type changed\n");
	}
	if(flags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
	{
		wprintf(L"\tCurrent type changed\n");
	}
	if(flags & MF_SOURCE_READERF_STREAMTICK)
	{
		wprintf(L"\tStream tick\n");
	}*/
}


void WMFVideoReader::OnReadSample(
	HRESULT hrStatus,
	DWORD dwStreamIndex,
	DWORD dwStreamFlags,
	LONGLONG llTimestamp,
	IMFSample* pSample // A pointer to the IMFSample interface of a media sample. This parameter might be NULL.
)
{
	ZoneScoped; // Tracy profiler

	if(SUCCEEDED(hrStatus))
	{
		num_pending_reads--;

		if(dwStreamIndex >= stream_is_video.size())
		{
			conPrint("Error, got invalid dwStreamIndex " + toString((uint64)dwStreamIndex));
			return;
		}
		const bool is_vid = stream_is_video[dwStreamIndex];
		if(is_vid)
		{
			//conPrint("got video sample");

			HRESULT hr;

			if(dwStreamFlags & MF_SOURCE_READERF_CURRENTMEDIATYPECHANGED)
			{
				// The current media has type changed for one or more streams.
				// This seems to happen when the video widths and heights are e.g. padded to a multiple of 16 for h264.

				// Get the media type from the stream.
				ComObHandle<IMFMediaType> media_type;
				hr = reader->GetCurrentMediaType(
					(DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM,
					&media_type.ptr
				);
				if(FAILED(hr))
					throw glare::Exception("GetCurrentMediaType failed: " + PlatformUtils::COMErrorString(hr));

				// Get the width and height
				UINT32 width = 0, height = 0;
				hr = MFGetAttributeSize(media_type.ptr, MF_MT_FRAME_SIZE, &width, &height);
				if(FAILED(hr))
					throw glare::Exception("MFGetAttributeSize failed: " + PlatformUtils::COMErrorString(hr));

				current_format.im_width = width;
				//stride_B = (size_t)current_format.im_width * 4; // NOTE: should use result of MF_MT_DEFAULT_STRIDE instead? 

				// Get the stride to find out if the bitmap is top-down or bottom-up.
				LONG lStride = 0;
				lStride = (LONG)MFGetAttributeUINT32(media_type.ptr, MF_MT_DEFAULT_STRIDE, 1);
			
				current_format.top_down = lStride > 0;
				current_format.stride_B = abs(lStride);
			}

			if(dwStreamFlags & MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)
			{
				// The format changed. Reconfigure the decoder.
				configureVideoDecoder(this->reader.ptr, dwStreamIndex, current_format);
			}

			ComObHandle<IMFMediaBuffer> media_buffer;
		
			if(pSample) // May be NULL at end of stream.
			{
				LONGLONG sample_time; // Presentation time of the sample, in 100-nanosecond units.
				hr = pSample->GetSampleTime(&sample_time);
				if(FAILED(hr))
					throw glare::Exception("GetSampleTime failed: " + PlatformUtils::COMErrorString(hr));

				LONGLONG sample_duration; // Duration of the sample, in 100-nanosecond units.
				hr = pSample->GetSampleDuration(&sample_duration);
				if(FAILED(hr))
					throw glare::Exception("GetSampleDuration failed: " + PlatformUtils::COMErrorString(hr));

				hr = pSample->ConvertToContiguousBuffer(&media_buffer.ptr); // Receives a pointer to the IMFMediaBuffer interface. The caller must release the interface.
				if(hr != S_OK) 
					throw glare::Exception("ConvertToContiguousBuffer failed: " + PlatformUtils::COMErrorString(hr));

				Reference<WMFSampleInfo> frame_info = allocWMFSampleInfo();
				frame_info->frame_time = sample_time * 1.0e-7;
				frame_info->frame_duration = sample_duration * 1.0e-7;
				frame_info->width  = current_format.im_width;
				frame_info->height = current_format.im_height;
				frame_info->top_down = current_format.top_down;

				if(decode_to_d3d_tex)
				{
					ComObHandle<IMFDXGIBuffer> dx_buffer;
					if(!media_buffer.queryInterface<IMFDXGIBuffer>(dx_buffer))
						throw glare::Exception("Failed to get IMFDXGIBuffer");

					ComObHandle<ID3D11Texture2D> d3d_tex;
					hr = dx_buffer->GetResource(__uuidof(ID3D11Texture2D), (void**)(&d3d_tex.ptr)); // Receives a pointer to the interface. The caller must release the interface.
					throwOnError(hr);

					// When decoding to NV12 the resource above is the decoder's whole picture buffer array, and this is the slice holding our frame.
					// (When Media Foundation inserts a video processor, e.g. for RGB32 output, the resource is a single texture and this is 0.)
					UINT subresource_index = 0;
					hr = dx_buffer->GetSubresourceIndex(&subresource_index);
					throwOnError(hr);

					// Direct3DUtils::saveTextureToBmp(std::string("frame " + toString(frame++) + ".bmp").c_str(), d3d_tex.ptr);

					//=======================================
					// Copy the tex.  This seems to be needed for the OpenGL texture sharing to pick up the texture change.
					// Hopefully can work out some better way of doing this.

					if(COPY_D3D_TEXTURES)
					{
						ComObHandle<ID3D11Device> d3d_device;
						d3d_tex->GetDevice(&d3d_device.ptr);

						ComObHandle<ID3D11DeviceContext> d3d_context;
						d3d_device->GetImmediateContext(&d3d_context.ptr);

						ComObHandle<ID3D11Texture2D> use_tex;
						{ // Scope for texture_pool mutex lock
							Lock mutex(texture_pool->mutex);
							if(texture_pool->free_textures.empty()) // If there are no free textures:
							{
								// Allocate a texture, add to used_textures.

								// conPrint("Allocating new D3D texture. (used_textures: " + toString(texture_pool->used_textures.size()) + ", free_textures: " + toString(texture_pool->free_textures.size()) + ")");

								// conPrint("Creating copy of texture " + toHexString((uint64)d3d_tex.ptr) + "...");
								D3D11_TEXTURE2D_DESC desc;
								d3d_tex->GetDesc(&desc);

								// We only want the one slice holding this frame, not the whole picture buffer array, so this is a single-slice texture
								// regardless of how deep the decoder's array is.
								D3D11_TEXTURE2D_DESC desc2;
								desc2.Width = desc.Width;
								desc2.Height = desc.Height;
								desc2.MipLevels = 1;
								desc2.ArraySize = 1;
								desc2.Format = desc.Format;
								desc2.SampleDesc = desc.SampleDesc;
								desc2.Usage = D3D11_USAGE_DEFAULT;
								// The only thing that reads these textures is the video processor that converts them to RGB, and D3D11_BIND_DECODER is
								// what CreateVideoProcessorInputView asks for.  (Video formats such as NV12 can't be created with no bind flags at all.)
								desc2.BindFlags = D3D11_BIND_DECODER;
								desc2.CPUAccessFlags = 0;
								desc2.MiscFlags = 0;

								ComObHandle<ID3D11Texture2D> texture_copy;
								hr = d3d_device->CreateTexture2D(&desc2, nullptr, &texture_copy.ptr);
								if(FAILED(hr))
								{
									// Some drivers won't make an NV12 texture with D3D11_BIND_DECODER even though they will take one as video processor
									// input, so fall back to a plain shader-resource texture rather than giving up on the video.
									desc2.BindFlags = D3D11_BIND_SHADER_RESOURCE;
									hr = d3d_device->CreateTexture2D(&desc2, nullptr, &texture_copy.ptr);
								}
								if(FAILED(hr))
									throw glare::Exception("Failed to create texture copy (" + toString(desc2.Width) + "x" + toString(desc2.Height) +
										", format " + toString((int)desc2.Format) + "): " + PlatformUtils::COMErrorString(hr));

								// conPrint("Texture copy: " + toHexString((uint64)texture_copy.ptr) + "...");

								texture_copy->AddRef();
								texture_pool->used_textures.insert(texture_copy.ptr);

								use_tex = texture_copy;
							}
							else // Else there is a free texture, use it:
							{
								ID3D11Texture2D* tex = texture_pool->free_textures.back();
								texture_pool->free_textures.pop_back();
								use_tex = tex;

								// Now we are using this texture, add to used_textures.
								texture_pool->used_textures.insert(tex);
							}
						} // End texture pool mutex scope.

						// Copy just our slice of the decoder's picture buffer array into our single-slice texture.
						d3d_context->CopySubresourceRegion(/*dest=*/use_tex.ptr, /*dest subresource=*/0, /*dest x=*/0, /*dest y=*/0, /*dest z=*/0,
							/*source=*/d3d_tex.ptr, /*source subresource=*/subresource_index, /*source box=*/nullptr);
				
						frame_info->d3d_tex = use_tex;
					}
					else // else if !COPY_D3D_TEXTURES:
					{
						frame_info->d3d_tex = d3d_tex;
					}
					
					//frame_info.media_buffer = (void*)media_buffer.ptr;
				}
				else // else if !decode_to_d3d_tex:
				{
					if(true) // If use IMF2DBuffer interface:
					{
						ComObHandle<IMF2DBuffer> buffer2d;
						if(!media_buffer.queryInterface(buffer2d))
							throw glare::Exception("failed to get IMF2DBuffer interface");
			
						BYTE* scanline0;
						LONG pitch;
						hr = buffer2d->Lock2D(&scanline0, &pitch);
						if(FAILED(hr))
							throw glare::Exception("Error: " + PlatformUtils::COMErrorString(hr));
			
						frame_info->frame_buffer = scanline0;
						frame_info->top_down = pitch > 0;
						frame_info->stride_B = abs(pitch);
						frame_info->media_buffer = media_buffer;
						frame_info->buffer2d = buffer2d;
					}
					else
					{
						BYTE* buffer;
						DWORD cur_len;
						hr = media_buffer->Lock(&buffer, /*max-len=*/NULL, &cur_len);
						if(FAILED(hr))
							throw glare::Exception("Lock failed: " + PlatformUtils::COMErrorString(hr));
			
						frame_info->frame_buffer = buffer;
						frame_info->stride_B = current_format.stride_B;
						frame_info->media_buffer = media_buffer;
					}
				}

				//this->reader_callback->frameDecoded(this, frame_info);
				this->frame_queue.enqueue(frame_info);
			}
		}
		else // else if !vid:
		{
			//conPrint("got audio sample");
		
			if(dwStreamFlags & MF_SOURCE_READERF_NATIVEMEDIATYPECHANGED)
			{
				// The format changed. Reconfigure the decoder.
				configureAudioStream(this->reader.ptr, dwStreamIndex, current_format);
			}

			ComObHandle<IMFMediaBuffer> media_buffer;

			if(pSample) // May be NULL at end of stream.
			{
				LONGLONG sample_time; // Presentation time of the sample, in 100-nanosecond units.
				HRESULT hr = pSample->GetSampleTime(&sample_time);
				if(FAILED(hr))
					throw glare::Exception("GetSampleTime failed: " + PlatformUtils::COMErrorString(hr));

				LONGLONG sample_duration; // Duration of the sample, in 100-nanosecond units.
				hr = pSample->GetSampleDuration(&sample_duration);
				if(FAILED(hr))
					throw glare::Exception("GetSampleDuration failed: " + PlatformUtils::COMErrorString(hr));

				hr = pSample->ConvertToContiguousBuffer(&media_buffer.ptr); // Receives a pointer to the IMFMediaBuffer interface. The caller must release the interface.
				if(hr != S_OK) 
					throw glare::Exception("ConvertToContiguousBuffer failed: " + PlatformUtils::COMErrorString(hr));

				// Lock buffer
				BYTE* buffer;
				DWORD cur_len; // Receives the length of the valid data in the buffer, in bytes
				hr = media_buffer->Lock(&buffer, /*max-len=*/NULL, &cur_len);
				if(FAILED(hr))
					throw glare::Exception("Lock failed: " + PlatformUtils::COMErrorString(hr));

				Reference<WMFSampleInfo> frame_info = allocWMFSampleInfo();
				frame_info->is_audio = true;
				frame_info->num_channels    = current_format.num_channels;
				frame_info->sample_rate_hz  = current_format.sample_rate_hz;
				frame_info->bits_per_sample = current_format.bits_per_sample;
				frame_info->frame_time     = sample_time * 1.0e-7;
				frame_info->frame_duration = sample_duration * 1.0e-7;
				frame_info->frame_buffer = buffer;
				frame_info->buffer_len_B = cur_len;
				frame_info->media_buffer_locked = true;
				frame_info->media_buffer = media_buffer;

				//this->reader_callback->frameDecoded(this, frame_info);
				this->frame_queue.enqueue(frame_info);
			}
		}

		if(dwStreamFlags & MF_SOURCE_READERF_ENDOFSTREAM)
		{
			// If we are just playing audio, or if we have reached the EOS on the video stream, insert a EOS sample into our output frame_queue.
			if(just_read_audio || is_vid)
			{
				//this->reader_callback->endOfStream(this);

				Reference<WMFSampleInfo> frame_info = allocWMFSampleInfo();
				frame_info->is_EOS_marker = true;
				this->frame_queue.enqueue(frame_info);
			}
		}
	}
	else
	{
		// There was an error while streaming.
		conPrint("OnReadSample: Error while streaming: " + PlatformUtils::COMErrorString(hrStatus));
	}
}


void WMFVideoReader::seekToStart()
{
	seek(0.0);
	timer.reset();
}


void WMFVideoReader::seek(double time)
{
	ZoneScoped; // Tracy profiler

	if(read_from_video_device)
		return; // Can't seek reading from a webcam etc.

	PROPVARIANT var;
	PropVariantInit(&var);

	var.vt = VT_I8;
	var.hVal.QuadPart = (LONGLONG)(time * 1.0e7); // 100-nanosecond units.

	HRESULT hr = this->reader->SetCurrentPosition(GUID_NULL, var);
	if(FAILED(hr))
		throw glare::Exception("SetCurrentPosition failed: " + PlatformUtils::COMErrorString(hr));
}


WMFSampleInfo* WMFVideoReader::allocWMFSampleInfo()
{
	ZoneScoped; // Tracy profiler

	// Allocate from pool allocator
	auto res = frame_info_allocator->alloc();
	//void* mem = frame_info_allocator->alloc(sizeof(WMFSampleInfo), 16);
	WMFSampleInfo* frame = ::new (res.ptr) WMFSampleInfo();
	frame->allocator = frame_info_allocator;
	frame->allocation_index = res.index;
	frame->texture_pool = this->texture_pool;
	return frame;
}


#if BUILD_TESTS


#include "../utils/TestUtils.h"
#include "../utils/CircularBuffer.h"
#include "../utils/Mutex.h"
#include "../utils/Lock.h"
#include "../utils/ThreadSafeQueue.h"


//class TestWMFVideoReaderCallback : public VideoReaderCallback
//{
//public:
//	virtual void frameDecoded(VideoReader* vid_reader, const Reference<SampleInfo>& frameinfo)
//	{
//		frame_queue->enqueue(frameinfo);
//	}
//
//	virtual void endOfStream(VideoReader* vid_reader)
//	{
//		frame_queue->enqueue(NULL);
//	}
//
//	ThreadSafeQueue<Reference<SampleInfo>>* frame_queue;
//};


void WMFVideoReader::test()
{
	try
	{
		//const std::string URL = "E:\\video\\gopro\\GP010415.MP4";
		//const std::string URL = "E:\\video\\Tokyo night drive 4K 2016.mp4";
		//const std::string URL = "E:\\video\\highway_timelapse_jim_lamaison.mp4";
		//const std::string URL = "D:\\art\\chaotica\\anim_test2\\anim_HEVC.mp4";
		//const std::string URL = "E:\\video\\vj\\anim.mp4";
		//const std::string URL = "http://video.chaoticafractals.com/videos/tatasz_skulkey_starshine.mp4";
		//const std::string URL = "E:\\video\\tatasz_skulkey_starshine.mp4";
		//const std::string URL = "E:\\video\\Koyaanisqatsi.1982.1080p.BRrip.x264.AAC.MVGroup.org.mp4";
		//const std::string URL = "E:\\video\\line 1 historical context.mp4";
		//const std::string URL = "https://fnd.fleek.co/fnd-prod/QmYKYb5ASLqPeVGoRBL8pLHq9y8oRCZZFTgdVo4ckvQy5D/nft.mp4"; // pitch is != width*4
		//const std::string URL = "http://video.chaoticafractals.com/videos/lindelokse_tatasz_dewberries.mp4";
		//const std::string URL = "https://fnd.fleek.co/fnd-prod/QmZD6JqWswoDRjpbFmVXkQ8jDbFd6rEuit3wboFD4z8XEe/nft.mp4"; // 17 s
		//const std::string URL = "E:\\video\\busted.mp4"; // 9 s
		//const std::string URL = "E:\\video\\aura_amethyst.mp4"; // has sound
		//const std::string URL = "D:\\audio\\signer - Isolated Dreams EP10\\signer - Isolated Dreams EP10 - 01 271 Redux- No sales pitch.mp3";
		//const std::string URL = "C:\\Users\\nick\\Downloads\\take2.mp4";
		//const std::string URL = "D:\\video\\gannet.MP4";
		//const std::string URL = "C:\\Users\\nick\\Videos\\2022-04-22 13-30-59.mp4";
		const std::string URL = "D:\\video\\Tideflood_1_mp4_16370957426315837076.mp4"; // video with no audio stream

		ThreadSafeQueue<Reference<SampleInfo>> frame_queue;
		//TestWMFVideoReaderCallback callback;

		const bool TEST_ASYNC_CALLBACK = true;
		//callback.frame_queue = &frame_queue;

		conPrint("Reading vid '" + URL + "'...");

		Timer timer;


		//// Create a GPU device.  Needed to get hardware accelerated decoding.
		ComObHandle<ID3D11Device> d3d_device;
		ComObHandle<IMFDXGIDeviceManager> device_manager;
		Direct3DUtils::createGPUDeviceAndMFDeviceManager(d3d_device, device_manager);

		WMFVideoReader reader(/*read_from_video_device*/false, /*just_read_audio=*/false, URL, /*async_mode=*/TEST_ASYNC_CALLBACK, device_manager.ptr, /*decode_to_d3d_tex=*/true);

		// Test interoperability with OpenGL
		WGL wgl_funcs;
		wgl_funcs.init();

		HANDLE interop_device_handle = wgl_funcs.wglDXOpenDeviceNV(d3d_device.ptr); // prepare for interoperability with opengl
		if(interop_device_handle == 0)
			throw glare::Exception("wglDXOpenDeviceNV failed.");


	


		conPrint("Reader construction took " + timer.elapsedString());
		

		//size_t audio_sample_index = 0;
		size_t frame_index = 0;
		//size_t vid_frame_index = 0;
		double last_frame_time = 0;
		Timer play_timer;
		int num_seeks_to_start = 0;

		if(TEST_ASYNC_CALLBACK) // If test async callback API:
		{
			for(int i=0; i<5; ++i)
				reader.startReadingNextSample();

			while(1)
			{
				// Wait until the play time is past the last frame time
				while(play_timer.elapsed() < last_frame_time)
					PlatformUtils::Sleep(1);

				// Check if there is a new frame to consume
				Reference<SampleInfo> front_frame;
				size_t queue_size;
				bool got_item = false;
				{
					Lock lock(frame_queue.getMutex());
					if(frame_queue.unlockedNonEmpty())
					{
						frame_queue.unlockedDequeue(front_frame);
						got_item = true;
					}
					queue_size = frame_queue.size();
				}
				if(got_item)
				{
					if(front_frame.nonNull())
					{
						if(front_frame->is_audio)
						{
							//conPrint("got audio frame, buffer size: " + toString(front_frame->buffer_len_B) + " B");

							const uint32 bytes_per_sample = front_frame->bits_per_sample / 8;
							const uint64 num_samples = front_frame->buffer_len_B / bytes_per_sample / front_frame->num_channels;
							printVar(num_samples);
							//audio_sample_index += num_samples;

							//double audio_time = audio_sample_index / 44100.0;

							//conPrint("Processing audio frame, frame time " + toString(front_frame->frame_time) + ", queue_size: " + toString(queue_size) + ", audio_time: " + toString(audio_time));
						}
						else
						{
							//conPrint("got video frame");

							conPrint("Processing video frame, frame time " + toString(front_frame->frame_time) + ", queue_size: " + toString(queue_size));

							WMFSampleInfo* wmf_frame = front_frame.downcastToPtr<WMFSampleInfo>();
							//Direct3DUtils::saveTextureToBmp("frames/test_frame_" + toString(vid_frame_index) + ".bmp", wmf_frame->d3d_tex.ptr);


							// Get as an OpenGL texture
							if(false)
							{
								OpenGLTextureRef opengl_tex = new OpenGLTexture();
								glGenTextures(1, &opengl_tex->texture_handle);

								const GLenum WGL_ACCESS_READ_ONLY_NV = 0x0;
								HANDLE interop_tex_ob = wgl_funcs.wglDXRegisterObjectNV(interop_device_handle, /*dxResource=*/wmf_frame->d3d_tex.ptr, /*name=*/opengl_tex->texture_handle, /*type=*/GL_TEXTURE_2D, /*access=*/WGL_ACCESS_READ_ONLY_NV);

								//HANDLE tex_interop_handle;
								BOOL res = wgl_funcs.wglDXLockObjectsNV(/*hDevice=*/interop_device_handle, /*count=*/1, &interop_tex_ob);


								res = wgl_funcs.wglDXUnlockObjectsNV(/*hDevice=*/interop_device_handle, /*count=*/1, &interop_tex_ob);
								if(!res)
									conPrint("Warning: wglDXUnlockObjectsNV failed.");

								res = wgl_funcs.wglDXUnregisterObjectNV(interop_device_handle, interop_tex_ob);
								if(!res)
									conPrint("Warning: wglDXUnregisterObjectNV failed.");

								opengl_tex = NULL;
							}








							//vid_frame_index++;
						}

						frame_index++;
						last_frame_time = front_frame->frame_time;

						

						
						// Simulate taking a long time with the frame:
						//PlatformUtils::Sleep(1000);

						reader.startReadingNextSample();
					}
					else
					{
						conPrint("Received EOS frame");

						/*if(frame_index != 0)//last_frame_time != 0)
						{
							conPrint("seeking to beginning...");
							const double fps = frame_index / play_timer.elapsed();
							conPrint("FPS processed: " + toString(fps));
							reader.seek(0.0);
						
							num_seeks_to_start++;
							frame_index = 0;
							last_frame_time = 0.0;
							play_timer.reset();

							for(int i=0; i<5; ++i)
								reader.startReadingNextFrame();

							if(num_seeks_to_start == 2)
								break;
						}*/
					}
				}
			}
		}
		else
		{
			while(1)
			{
				Reference<SampleInfo> frame_info = reader.getAndLockNextSample(/*just_get_vid_sample=*/false);

				if(frame_info.nonNull())
				{
					//const FormatInfo& format = reader.getCurrentFormat();

					/*ImageMapUInt8 map(format.im_width, format.im_height, 3);
					for(uint32 y=0; y<format.im_height; ++y)
					{
						BYTE* scanline = frame_buffer + (size_t)y * stride_B;
				
						for(uint32 x=0; x<format.im_width; ++x)
						{
							map.getPixel(x, y)[0] = scanline[x*4 + 2];
							map.getPixel(x, y)[1] = scanline[x*4 + 1];
							map.getPixel(x, y)[2] = scanline[x*4 + 0];
						}
					}
					PNGDecoder::write(map, "D:\\indigo_temp\\movie_output\\frame_" + toString(frame_index) + ".png");
					conPrint("Saved frame " + toString(frame_index));*/

					if(frame_index % 100 == 0)
					{
						const double fps = frame_index / timer.elapsed();
						conPrint("FPS: " + toString(fps));
					}
				}
				else
				{
					conPrint("Reached EOF.");
					reader.seek(0.0);
					num_seeks_to_start++;
					if(num_seeks_to_start == 1)
						break;
				}

				frame_index++;

				//if(frame_index == 10)
				//	break;//TEMP
			}
		}

		const double fps = frame_index / timer.elapsed();
		conPrint("FPS processed: " + toString(fps));

		printVar(reader.frame_info_allocator->numAllocatedObs());
		testAssert(reader.frame_info_allocator->numAllocatedBlocks() == 1);



		if(interop_device_handle)
		{
			const BOOL res = wgl_funcs.wglDXCloseDeviceNV(interop_device_handle); // close interoperability with opengl
			assertOrDeclareUsed(res);
		}


		//if(debug)
		//{
		//	//debug->ReportLiveObjects(DXGI_DEBUG_ALL, DXGI_DEBUG_RLO_ALL); // NOTE: need to link to dxguid.lib to get DXGI_DEBUG_ALL symbol.
		//}
	}
	catch(glare::Exception& e)
	{
		failTest(e.what());
	}

	//IDXGIDebug::ReportLiveObjects(DXGI_DEBUG_ALL, DXGI_DEBUG_RLO_ALL);
	//auto handle = GetModuleHandle(L"dxgidebug.dll");
	//if(handle != INVALID_HANDLE_VALUE)
	//{
	//	auto fun = reinterpret_cast<decltype(&DXGIGetDebugInterface)>(GetProcAddress(handle, "DXGIGetDebugInterface"));
	//	if (fun) // TODO FIXME: "DXGIGetDebugInterface" not found on certain systems
	//	{
	//		IDXGIDebug* pDebug = nullptr;
	//		fun(__uuidof(IDXGIDebug), (void**)&pDebug);
	//		if (pDebug)
	//		{
	//			pDebug->ReportLiveObjects(DXGI_DEBUG_ALL, DXGI_DEBUG_RLO_ALL);
	//		}
	//	}
	//}
	
}


#endif // BUILD_TESTS


#endif // _WIN32
