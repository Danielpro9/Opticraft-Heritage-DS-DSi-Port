#pragma once

#include <istream>
#include <memory>

// Streaming PNG decoder for the DSi build.
//
// The generic path (stb_image) holds, at its peak, the inflated scanlines, a
// second buffer with the converted pixels, and BufferedImage's own copy of
// them: three to four times the size of the image in main RAM, for a moment,
// every time a texture is read. On a menu texture that is megabytes of heap
// the arena then keeps (log 52eef065: 3.0 MB at the title screen before the
// menu's textures, 4.6 MB after them), and on a 4 MB console it is the
// difference between a texture loading and not.
//
// This decoder inflates one scanline at a time straight into the final RGBA
// buffer -- or, when asked, into a smaller one (box filter, alpha weighted) --
// so the peak is the output buffer plus a few kilobytes.

// Reads the dimensions from the IHDR of the PNG at the stream's current
// position and puts the stream back where it was. False if it is not a PNG, or
// the stream cannot seek back.
bool dsiPngPeekSize(std::istream &in, int &width, int &height);

// Decodes the PNG at the stream's current position into RGBA8.
//   targetWidth/targetHeight: size of the result. Equal to the image's, or
//   smaller (box-filtered); 0 or larger than the image's means "the image's
//   own". outWidth/outHeight report what was produced.
// Returns false, with the stream restored, for anything it does not handle
// (interlaced, malformed, not a PNG): the caller then falls back to stb_image.
bool dsiPngDecodeRgba(std::istream &in, int targetWidth, int targetHeight,
                      std::unique_ptr<unsigned char[]> &out, int &outWidth, int &outHeight);

// Row sink for dsiPngDecodeRows(): called once per scanline, top to bottom, with
// the row as RGBA8 (valid only during the call). Return false to abort.
typedef bool (*DsiPngRowSink)(void *user, int y, const unsigned char *rgba, int width, int height);

// Decodes the PNG at the stream's current position scanline by scanline into
// `sink`, never holding the image: the peak is a few kilobytes of rows and the
// inflate state. Same limits and stream restoring as dsiPngDecodeRgba().
bool dsiPngDecodeRows(std::istream &in, DsiPngRowSink sink, void *user);
