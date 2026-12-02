/*=====================================================================
MP4BoxParser.cpp
----------------
Copyright Glare Technologies Limited 2026 -
=====================================================================*/
#include "MP4BoxParser.h"


#include "../utils/Exception.h"
#include "../utils/MemMappedFile.h"
#include <cmath>


namespace MP4BoxParser
{


void parseBoxes(const uint8* data, uint64 start, uint64 end, std::vector<Box>& boxes_out)
{
	boxes_out.clear();

	uint64 pos = start;
	while(pos < end)
	{
		if(end - pos < 8)
			throw glare::Exception("MP4: truncated box header");

		Box box;
		box.offset = pos;
		box.type = readBE32(data + pos + 4);

		const uint32 size32 = readBE32(data + pos);
		if(size32 == 1) // 64-bit size follows the type
		{
			if(end - pos < 16)
				throw glare::Exception("MP4: truncated box header");
			box.size = readBE64(data + pos + 8);
			box.header_size = 16;
		}
		else if(size32 == 0) // Box extends to the end of the enclosing range
		{
			box.size = end - pos;
			box.header_size = 8;
		}
		else
		{
			box.size = size32;
			box.header_size = 8;
		}

		if(box.size < box.header_size || box.size > end - pos)
			throw glare::Exception("MP4: invalid box size");

		boxes_out.push_back(box);
		pos += box.size;
	}
}


// Returns the first box of the given type in boxes, or NULL if there is none.
static const Box* findBox(const std::vector<Box>& boxes, const char* type)
{
	const uint32 fourcc = makeFourCC(type);
	for(size_t i=0; i<boxes.size(); ++i)
		if(boxes[i].type == fourcc)
			return &boxes[i];
	return NULL;
}


// Returns true if the trak box is a video track, i.e. its trak/mdia/hdlr handler type is 'vide'.
static bool isVideoTrack(const uint8* data, const Box& trak)
{
	std::vector<Box> trak_children;
	parseBoxes(data, trak.payloadBegin(), trak.payloadEnd(), trak_children);
	const Box* mdia = findBox(trak_children, "mdia");
	if(!mdia)
		return false;

	std::vector<Box> mdia_children;
	parseBoxes(data, mdia->payloadBegin(), mdia->payloadEnd(), mdia_children);
	const Box* hdlr = findBox(mdia_children, "hdlr");
	if(!hdlr)
		return false;

	// Full box: version and flags (4 bytes), pre_defined (4 bytes), handler_type (4 bytes)
	if(hdlr->payloadEnd() - hdlr->payloadBegin() < 12)
		throw glare::Exception("MP4: truncated hdlr box");

	return readBE32(data + hdlr->payloadBegin() + 8) == makeFourCC("vide");
}


// Gets the clockwise rotation from the transformation matrix in the tkhd box of the trak box.
static int getTrackRotationDegrees(const uint8* data, const Box& trak)
{
	std::vector<Box> trak_children;
	parseBoxes(data, trak.payloadBegin(), trak.payloadEnd(), trak_children);
	const Box* tkhd = findBox(trak_children, "tkhd");
	if(!tkhd)
		throw glare::Exception("MP4: trak box without tkhd box");

	const uint64 payload_size = tkhd->payloadEnd() - tkhd->payloadBegin();
	if(payload_size < 1)
		throw glare::Exception("MP4: truncated tkhd box");

	// Full box: version and flags (4 bytes), then creation time, modification time, track ID, reserved, duration (20 bytes for version 0, 32 bytes for version 1),
	// then reserved (8 bytes), layer, alternate group, volume, reserved (2 bytes each), then the 3x3 matrix.
	const uint8 version = data[tkhd->payloadBegin()];
	const uint64 matrix_offset = (version == 1) ? 52 : 40;
	if(payload_size < matrix_offset + 9 * 4)
		throw glare::Exception("MP4: truncated tkhd box");

	// The matrix is {a, b, u, c, d, v, x, y, w}, and maps a point (p, q) in the frame to (a*p + c*q + x, b*p + d*q + y) on the display, with y pointing down.
	// a, b, c, d are 16.16 fixed point, but only their ratio matters here.
	const uint8* matrix = data + tkhd->payloadBegin() + matrix_offset;
	const int32 a = (int32)readBE32(matrix);
	const int32 b = (int32)readBE32(matrix + 4);
	if(a == 0 && b == 0)
		return 0;

	// (1, 0) maps to (a, b), so the clockwise rotation is atan2(b, a).  Round to the nearest multiple of 90 degrees.
	const double angle_deg = std::atan2((double)b, (double)a) * (180.0 / 3.14159265358979323846);
	const int quarter_turns = (int)std::floor(angle_deg / 90.0 + 0.5);
	return ((quarter_turns % 4) + 4) % 4 * 90;
}


int getVideoRotationDegrees(const uint8* data, size_t data_size)
{
	std::vector<Box> top_level_boxes;
	parseBoxes(data, 0, data_size, top_level_boxes);

	const Box* moov = findBox(top_level_boxes, "moov");
	if(!moov)
		throw glare::Exception("MP4: no moov box");

	std::vector<Box> moov_children;
	parseBoxes(data, moov->payloadBegin(), moov->payloadEnd(), moov_children);

	for(size_t i=0; i<moov_children.size(); ++i)
		if(moov_children[i].type == makeFourCC("trak") && isVideoTrack(data, moov_children[i]))
			return getTrackRotationDegrees(data, moov_children[i]);

	return 0;
}


int getVideoRotationDegreesForFile(const string_view path)
{
	MemMappedFile file(path); // Only the box headers and moov box get touched, so a large file isn't read in.
	return getVideoRotationDegrees((const uint8*)file.fileData(), file.fileSize());
}


} // end namespace MP4BoxParser


#if BUILD_TESTS


#include "../utils/TestUtils.h"
#include "../utils/ConPrint.h"
#include <cstring>


static void appendBE32(std::vector<uint8>& v, uint32 x)
{
	v.push_back((uint8)(x >> 24));
	v.push_back((uint8)(x >> 16));
	v.push_back((uint8)(x >> 8));
	v.push_back((uint8)x);
}


static std::vector<uint8> makeBox(const char* type, const std::vector<uint8>& payload)
{
	std::vector<uint8> v;
	appendBE32(v, (uint32)(8 + payload.size()));
	v.insert(v.end(), type, type + 4);
	v.insert(v.end(), payload.begin(), payload.end());
	return v;
}


static std::vector<uint8> concat(const std::vector<uint8>& a, const std::vector<uint8>& b)
{
	std::vector<uint8> v = a;
	v.insert(v.end(), b.begin(), b.end());
	return v;
}


// Makes a trak box with a version 0 tkhd box with the given matrix values a, b, c, d (16.16 fixed point), and a hdlr box with the given handler type.
static std::vector<uint8> makeTrak(const char* handler_type, int32 a, int32 b, int32 c, int32 d)
{
	std::vector<uint8> tkhd_payload(40, 0); // version and flags, times, track ID, reserved, duration, reserved, layer, alternate group, volume, reserved
	const int32 matrix[9] = { a, b, 0, c, d, 0, 0, 0, 0x40000000 };
	for(int i=0; i<9; ++i)
		appendBE32(tkhd_payload, (uint32)matrix[i]);
	appendBE32(tkhd_payload, 1080 << 16); // width
	appendBE32(tkhd_payload, 1920 << 16); // height

	std::vector<uint8> hdlr_payload(8, 0); // version and flags, pre_defined
	hdlr_payload.insert(hdlr_payload.end(), handler_type, handler_type + 4);
	hdlr_payload.resize(hdlr_payload.size() + 12 + 1, 0); // reserved, empty name string

	return makeBox("trak", concat(makeBox("tkhd", tkhd_payload), makeBox("mdia", makeBox("hdlr", hdlr_payload))));
}


static std::vector<uint8> makeFile(const std::vector<uint8>& moov_payload)
{
	const std::vector<uint8> ftyp_payload = { 'i', 's', 'o', 'm', 0, 0, 2, 0 };
	return concat(makeBox("ftyp", ftyp_payload), makeBox("moov", moov_payload));
}


static int getRotation(const std::vector<uint8>& file)
{
	return MP4BoxParser::getVideoRotationDegrees(file.data(), file.size());
}


void MP4BoxParser::test()
{
	conPrint("MP4BoxParser::test()");

	const int32 one = 0x10000;

	//-------------------- Test rotations --------------------
	testAssert(getRotation(makeFile(makeTrak("vide", one, 0, 0, one))) == 0);
	testAssert(getRotation(makeFile(makeTrak("vide", 0, one, -one, 0))) == 90); // As written by iPhones for portrait videos
	testAssert(getRotation(makeFile(makeTrak("vide", -one, 0, 0, -one))) == 180);
	testAssert(getRotation(makeFile(makeTrak("vide", 0, -one, one, 0))) == 270);

	// Non-unit scale
	testAssert(getRotation(makeFile(makeTrak("vide", 0, 2 * one, -2 * one, 0))) == 90);

	//-------------------- Test that the video track is used, not an earlier sound track --------------------
	testAssert(getRotation(makeFile(concat(makeTrak("soun", one, 0, 0, one), makeTrak("vide", 0, one, -one, 0)))) == 90);
	testAssert(getRotation(makeFile(concat(makeTrak("vide", 0, one, -one, 0), makeTrak("soun", one, 0, 0, one)))) == 90);

	//-------------------- Test no video track --------------------
	testAssert(getRotation(makeFile(makeTrak("soun", 0, one, -one, 0))) == 0);

	//-------------------- Test malformed input --------------------
	{
		const std::vector<uint8> file = makeFile(makeTrak("vide", 0, one, -one, 0));

		// Every truncation should either throw or be handled, but not crash.
		for(size_t len=0; len<file.size(); ++len)
		{
			try
			{
				MP4BoxParser::getVideoRotationDegrees(file.data(), len);
			}
			catch(glare::Exception&)
			{}
		}

		try
		{
			getRotation(std::vector<uint8>{ 0, 0, 0, 8, 'f', 't', 'y', 'p' });
			failTest("Expected exception");
		}
		catch(glare::Exception&)
		{}
	}

	conPrint("MP4BoxParser::test() done.");
}


#endif // BUILD_TESTS
