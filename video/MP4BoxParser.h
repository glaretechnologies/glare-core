/*=====================================================================
MP4BoxParser.h
--------------
Copyright Glare Technologies Limited 2026 -
=====================================================================*/
#pragma once


#include "../utils/Platform.h"
#include "../utils/string_view.h"
#include <vector>


/*=====================================================================
MP4BoxParser
------------
Parsing of the box (atom) structure of MP4 files, and reading of some
information from it.

The input is treated as untrusted: all box sizes and offsets are bounds-checked, and
glare::Exception is thrown if the file is malformed.
=====================================================================*/
namespace MP4BoxParser
{


inline uint32 makeFourCC(const char* s)
{
	return ((uint32)(uint8)s[0] << 24) | ((uint32)(uint8)s[1] << 16) | ((uint32)(uint8)s[2] << 8) | (uint32)(uint8)s[3];
}


inline uint32 readBE32(const uint8* p)
{
	return ((uint32)p[0] << 24) | ((uint32)p[1] << 16) | ((uint32)p[2] << 8) | (uint32)p[3];
}


inline uint64 readBE64(const uint8* p)
{
	return ((uint64)readBE32(p) << 32) | (uint64)readBE32(p + 4);
}


inline void writeBE32(uint8* p, uint32 x)
{
	p[0] = (uint8)(x >> 24);
	p[1] = (uint8)(x >> 16);
	p[2] = (uint8)(x >> 8);
	p[3] = (uint8)x;
}


inline void writeBE64(uint8* p, uint64 x)
{
	writeBE32(p, (uint32)(x >> 32));
	writeBE32(p + 4, (uint32)x);
}


struct Box
{
	uint64 payloadBegin() const { return offset + header_size; }
	uint64 payloadEnd() const { return offset + size; }

	uint64 offset; // Offset of the start of the box header
	uint64 size; // Total size, including the header
	uint64 header_size; // 8, or 16 if a 64-bit size is used
	uint32 type;
};


// Parses the sequence of boxes in data[start, end).  Throws glare::Exception if the boxes don't exactly fill the range.
void parseBoxes(const uint8* data, uint64 start, uint64 end, std::vector<Box>& boxes_out);


// Returns the clockwise rotation in degrees (0, 90, 180 or 270) that the first video track should be displayed with,
// from the track header matrix.  Phones store portrait videos as landscape frames with a 90 degree rotation, for example.
// Returns 0 if there is no video track.
// Throws glare::Exception if the data isn't a valid MP4 file.
int getVideoRotationDegrees(const uint8* data, size_t data_size);

// Throws glare::Exception if the file can't be read, or isn't a valid MP4 file.
int getVideoRotationDegreesForFile(const string_view path);


void test();


} // end namespace MP4BoxParser
