#include "dsi/java/DsiPngStream.h"

#ifdef DSI_PLATFORM

#include <zlib.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <new>
#include <vector>

namespace
{
inline std::uint32_t be32(const unsigned char *p)
{
	return (static_cast<std::uint32_t>(p[0]) << 24) | (static_cast<std::uint32_t>(p[1]) << 16) |
		(static_cast<std::uint32_t>(p[2]) << 8) | static_cast<std::uint32_t>(p[3]);
}

inline bool isType(const unsigned char *p, const char *type)
{
	return p[0] == static_cast<unsigned char>(type[0]) && p[1] == static_cast<unsigned char>(type[1]) &&
		p[2] == static_cast<unsigned char>(type[2]) && p[3] == static_cast<unsigned char>(type[3]);
}

const unsigned char kSignature[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};

struct Header
{
	std::uint32_t width = 0;
	std::uint32_t height = 0;
	int depth = 0;
	int colorType = 0;
	int interlace = 0;
};

bool readExact(std::istream &in, unsigned char *dst, std::size_t n)
{
	in.read(reinterpret_cast<char *>(dst), static_cast<std::streamsize>(n));
	return static_cast<std::size_t>(in.gcount()) == n;
}

bool readHeader(std::istream &in, Header &hdr)
{
	unsigned char sig[8];
	if (!readExact(in, sig, 8) || std::memcmp(sig, kSignature, 8) != 0)
		return false;
	unsigned char chunk[8 + 13 + 4];
	if (!readExact(in, chunk, sizeof(chunk)))
		return false;
	if (be32(chunk) != 13 || !isType(chunk + 4, "IHDR"))
		return false;
	hdr.width = be32(chunk + 8);
	hdr.height = be32(chunk + 12);
	hdr.depth = chunk[16];
	hdr.colorType = chunk[17];
	hdr.interlace = chunk[20];
	return true;
}

// Samples per pixel for each PNG colour type; 0 for an invalid one.
int channelsFor(int colorType)
{
	switch (colorType)
	{
		case 0: return 1;
		case 2: return 3;
		case 3: return 1;
		case 4: return 2;
		case 6: return 4;
		default: return 0;
	}
}

bool depthAllowed(int colorType, int depth)
{
	switch (colorType)
	{
		case 0: return depth == 1 || depth == 2 || depth == 4 || depth == 8 || depth == 16;
		case 3: return depth == 1 || depth == 2 || depth == 4 || depth == 8;
		default: return depth == 8 || depth == 16;
	}
}

// Feeds inflate with the data of the IDAT chunks, in order, skipping everything
// else (and the CRCs) between them.
class IdatSource
{
public:
	IdatSource(std::istream &stream, std::uint32_t firstLength) : in(stream), left(firstLength), inIdat(true) {}

	// Up to cap bytes of compressed data; got == 0 on the end of the image data.
	bool read(unsigned char *buf, std::size_t cap, std::size_t &got)
	{
		got = 0;
		while (left == 0)
		{
			if (finished)
				return true;
			if (inIdat)
			{
				unsigned char crc[4];
				if (!readExact(in, crc, 4))
					return false;
				inIdat = false;
			}
			unsigned char head[8];
			if (!readExact(in, head, 8))
				return false;
			const std::uint32_t length = be32(head);
			if (isType(head + 4, "IDAT"))
			{
				left = length;
				inIdat = true;
			}
			else if (isType(head + 4, "IEND"))
			{
				finished = true;
				return true;
			}
			else
			{
				in.ignore(static_cast<std::streamsize>(length) + 4);
				if (!in)
					return false;
			}
		}
		const std::size_t n = left < cap ? static_cast<std::size_t>(left) : cap;
		if (!readExact(in, buf, n))
			return false;
		left -= static_cast<std::uint32_t>(n);
		got = n;
		return true;
	}

private:
	std::istream &in;
	std::uint32_t left;
	bool inIdat;
	bool finished = false;
};

inline int paeth(int a, int b, int c)
{
	const int p = a + b - c;
	int pa = p - a;
	if (pa < 0) pa = -pa;
	int pb = p - b;
	if (pb < 0) pb = -pb;
	int pc = p - c;
	if (pc < 0) pc = -pc;
	if (pa <= pb && pa <= pc) return a;
	if (pb <= pc) return b;
	return c;
}

bool unfilter(unsigned char *row, const unsigned char *prev, std::size_t rowBytes, std::size_t bpp, int type)
{
	switch (type)
	{
		case 0:
			break;
		case 1:
			for (std::size_t i = bpp; i < rowBytes; ++i)
				row[i] = static_cast<unsigned char>(row[i] + row[i - bpp]);
			break;
		case 2:
			for (std::size_t i = 0; i < rowBytes; ++i)
				row[i] = static_cast<unsigned char>(row[i] + prev[i]);
			break;
		case 3:
			for (std::size_t i = 0; i < rowBytes; ++i)
			{
				const int left = i >= bpp ? row[i - bpp] : 0;
				row[i] = static_cast<unsigned char>(row[i] + ((left + prev[i]) >> 1));
			}
			break;
		case 4:
			for (std::size_t i = 0; i < rowBytes; ++i)
			{
				const int a = i >= bpp ? row[i - bpp] : 0;
				const int c = i >= bpp ? prev[i - bpp] : 0;
				row[i] = static_cast<unsigned char>(row[i] + paeth(a, prev[i], c));
			}
			break;
		default:
			return false;
	}
	return true;
}

struct Transparency
{
	bool hasKey = false;
	std::uint16_t keyR = 0, keyG = 0, keyB = 0; // colour types 0 and 2
	unsigned char paletteAlpha[256];
	Transparency() { std::memset(paletteAlpha, 255, sizeof(paletteAlpha)); }
};

// One unfiltered scanline to RGBA8.
void rowToRgba(const unsigned char *src, std::uint32_t width, int colorType, int depth,
	const unsigned char *palette, const Transparency &trns, unsigned char *dst)
{
	switch (colorType)
	{
		case 6:
			if (depth == 8)
			{
				std::memcpy(dst, src, static_cast<std::size_t>(width) * 4u);
			}
			else
			{
				for (std::uint32_t x = 0; x < width; ++x)
				{
					dst[x * 4 + 0] = src[x * 8 + 0];
					dst[x * 4 + 1] = src[x * 8 + 2];
					dst[x * 4 + 2] = src[x * 8 + 4];
					dst[x * 4 + 3] = src[x * 8 + 6];
				}
			}
			break;
		case 2:
			for (std::uint32_t x = 0; x < width; ++x)
			{
				unsigned char r, g, b;
				std::uint32_t rawR, rawG, rawB;
				if (depth == 8)
				{
					r = src[x * 3 + 0]; g = src[x * 3 + 1]; b = src[x * 3 + 2];
					rawR = r; rawG = g; rawB = b;
				}
				else
				{
					r = src[x * 6 + 0]; g = src[x * 6 + 2]; b = src[x * 6 + 4];
					rawR = (static_cast<std::uint32_t>(src[x * 6 + 0]) << 8) | src[x * 6 + 1];
					rawG = (static_cast<std::uint32_t>(src[x * 6 + 2]) << 8) | src[x * 6 + 3];
					rawB = (static_cast<std::uint32_t>(src[x * 6 + 4]) << 8) | src[x * 6 + 5];
				}
				dst[x * 4 + 0] = r;
				dst[x * 4 + 1] = g;
				dst[x * 4 + 2] = b;
				dst[x * 4 + 3] = (trns.hasKey && rawR == trns.keyR && rawG == trns.keyG && rawB == trns.keyB) ? 0 : 255;
			}
			break;
		case 4:
			for (std::uint32_t x = 0; x < width; ++x)
			{
				const unsigned char v = depth == 8 ? src[x * 2] : src[x * 4];
				dst[x * 4 + 0] = v;
				dst[x * 4 + 1] = v;
				dst[x * 4 + 2] = v;
				dst[x * 4 + 3] = depth == 8 ? src[x * 2 + 1] : src[x * 4 + 2];
			}
			break;
		case 3:
			for (std::uint32_t x = 0; x < width; ++x)
			{
				unsigned index;
				if (depth == 8)
				{
					index = src[x];
				}
				else
				{
					const unsigned perByte = 8u / static_cast<unsigned>(depth);
					const unsigned shift = 8u - static_cast<unsigned>(depth) * (1u + x % perByte);
					index = (src[x / perByte] >> shift) & ((1u << depth) - 1u);
				}
				dst[x * 4 + 0] = palette[index * 3 + 0];
				dst[x * 4 + 1] = palette[index * 3 + 1];
				dst[x * 4 + 2] = palette[index * 3 + 2];
				dst[x * 4 + 3] = trns.paletteAlpha[index];
			}
			break;
		default: // 0: grey
			for (std::uint32_t x = 0; x < width; ++x)
			{
				std::uint32_t raw;
				unsigned char v;
				if (depth == 16)
				{
					raw = (static_cast<std::uint32_t>(src[x * 2]) << 8) | src[x * 2 + 1];
					v = src[x * 2];
				}
				else if (depth == 8)
				{
					raw = src[x];
					v = src[x];
				}
				else
				{
					const unsigned perByte = 8u / static_cast<unsigned>(depth);
					const unsigned shift = 8u - static_cast<unsigned>(depth) * (1u + x % perByte);
					const unsigned maxValue = (1u << depth) - 1u;
					raw = (src[x / perByte] >> shift) & maxValue;
					v = static_cast<unsigned char>(raw * 255u / maxValue);
				}
				dst[x * 4 + 0] = v;
				dst[x * 4 + 1] = v;
				dst[x * 4 + 2] = v;
				dst[x * 4 + 3] = (trns.hasKey && raw == trns.keyR) ? 0 : 255;
			}
			break;
	}
}

// Box filter over the source pixels that land in each target pixel, colour
// weighted by alpha so a transparent border does not darken the edge.
class BoxScaler
{
public:
	BoxScaler(std::uint32_t srcW, std::uint32_t srcH, std::uint32_t dstW, std::uint32_t dstH, unsigned char *dst)
		: dstWidth(dstW), dstHeight(dstH), output(dst), sums(static_cast<std::size_t>(dstW) * 5u, 0u),
		  columnOf(srcW)
	{
		const std::uint32_t stepX = static_cast<std::uint32_t>((static_cast<std::uint64_t>(dstW) << 16) / srcW);
		for (std::uint32_t x = 0; x < srcW; ++x)
		{
			std::uint32_t tx = static_cast<std::uint32_t>((static_cast<std::uint64_t>(x) * stepX) >> 16);
			columnOf[x] = static_cast<std::uint16_t>(tx < dstW ? tx : dstW - 1u);
		}
		stepY = static_cast<std::uint32_t>((static_cast<std::uint64_t>(dstH) << 16) / srcH);
	}

	void addRow(std::uint32_t y, const unsigned char *rgba, std::uint32_t srcW)
	{
		std::uint32_t ty = static_cast<std::uint32_t>((static_cast<std::uint64_t>(y) * stepY) >> 16);
		if (ty >= dstHeight)
			ty = dstHeight - 1u;
		if (ty != currentRow)
		{
			flush();
			currentRow = ty;
		}
		for (std::uint32_t x = 0; x < srcW; ++x)
		{
			std::uint32_t *s = &sums[static_cast<std::size_t>(columnOf[x]) * 5u];
			const std::uint32_t a = rgba[x * 4 + 3];
			s[0] += rgba[x * 4 + 0] * a;
			s[1] += rgba[x * 4 + 1] * a;
			s[2] += rgba[x * 4 + 2] * a;
			s[3] += a;
			s[4] += 1u;
		}
	}

	void flush()
	{
		if (currentRow == kNone)
			return;
		unsigned char *row = output + static_cast<std::size_t>(currentRow) * dstWidth * 4u;
		for (std::uint32_t x = 0; x < dstWidth; ++x)
		{
			std::uint32_t *s = &sums[static_cast<std::size_t>(x) * 5u];
			if (s[4] == 0u || s[3] == 0u)
			{
				row[x * 4 + 0] = row[x * 4 + 1] = row[x * 4 + 2] = 0;
				row[x * 4 + 3] = 0;
			}
			else
			{
				row[x * 4 + 0] = static_cast<unsigned char>((s[0] + s[3] / 2u) / s[3]);
				row[x * 4 + 1] = static_cast<unsigned char>((s[1] + s[3] / 2u) / s[3]);
				row[x * 4 + 2] = static_cast<unsigned char>((s[2] + s[3] / 2u) / s[3]);
				row[x * 4 + 3] = static_cast<unsigned char>((s[3] + s[4] / 2u) / s[4]);
			}
			s[0] = s[1] = s[2] = s[3] = s[4] = 0u;
		}
		currentRow = kNone;
	}

private:
	static constexpr std::uint32_t kNone = 0xffffffffu;
	std::uint32_t dstWidth;
	std::uint32_t dstHeight;
	unsigned char *output;
	std::vector<std::uint32_t> sums;
	std::vector<std::uint16_t> columnOf;
	std::uint32_t stepY = 0;
	std::uint32_t currentRow = kNone;
};
} // namespace

bool dsiPngPeekSize(std::istream &in, int &width, int &height)
{
	const std::istream::pos_type start = in.tellg();
	if (start == std::istream::pos_type(-1))
		return false;
	Header hdr;
	const bool ok = readHeader(in, hdr);
	in.clear();
	in.seekg(start);
	if (!ok || hdr.width == 0 || hdr.height == 0 || hdr.width > 16384 || hdr.height > 16384)
		return false;
	width = static_cast<int>(hdr.width);
	height = static_cast<int>(hdr.height);
	return true;
}

static bool decodeImpl(std::istream &in, int targetWidth, int targetHeight,
                       std::unique_ptr<unsigned char[]> &out, int &outWidth, int &outHeight,
                       DsiPngRowSink sink, void *sinkUser)
{
	const std::istream::pos_type start = in.tellg();
	if (start == std::istream::pos_type(-1))
		return false;

	bool ok = false;
	z_stream strm;
	bool inflateStarted = false;
	std::unique_ptr<unsigned char[]> result;
	std::uint32_t dstW = 0, dstH = 0;

	do
	{
		Header hdr;
		if (!readHeader(in, hdr))
			break;
		const int channels = channelsFor(hdr.colorType);
		if (channels == 0 || !depthAllowed(hdr.colorType, hdr.depth) || hdr.interlace != 0)
			break;
		if (hdr.width == 0 || hdr.height == 0 || hdr.width > 4096 || hdr.height > 4096)
			break;
		const std::uint64_t pixels = static_cast<std::uint64_t>(hdr.width) * hdr.height;
		if (pixels > (16u << 20) / 4u)
			break;

		dstW = hdr.width;
		dstH = hdr.height;
		if (targetWidth > 0 && targetHeight > 0 &&
			static_cast<std::uint32_t>(targetWidth) <= hdr.width && static_cast<std::uint32_t>(targetHeight) <= hdr.height)
		{
			dstW = static_cast<std::uint32_t>(targetWidth);
			dstH = static_cast<std::uint32_t>(targetHeight);
		}
		if (sink != nullptr)
		{
			dstW = hdr.width;
			dstH = hdr.height;
		}
		const bool scaled = sink == nullptr && (dstW != hdr.width || dstH != hdr.height);

		const std::size_t bitsPerPixel = static_cast<std::size_t>(channels) * static_cast<std::size_t>(hdr.depth);
		const std::size_t rowBytes = (hdr.width * bitsPerPixel + 7u) / 8u;
		const std::size_t bpp = bitsPerPixel >= 8u ? bitsPerPixel / 8u : 1u;

		// Chunks up to the first IDAT: palette and transparency.
		unsigned char palette[256 * 3];
		std::memset(palette, 0, sizeof(palette));
		Transparency trns;
		std::uint32_t idatLength = 0;
		bool gotIdat = false;
		for (;;)
		{
			unsigned char head[8];
			if (!readExact(in, head, 8))
				break;
			const std::uint32_t length = be32(head);
			if (isType(head + 4, "IDAT"))
			{
				idatLength = length;
				gotIdat = true;
				break;
			}
			if (isType(head + 4, "IEND"))
				break;
			if (isType(head + 4, "PLTE") && length <= sizeof(palette) && length % 3u == 0u)
			{
				if (!readExact(in, palette, length))
					break;
			}
			else if (isType(head + 4, "tRNS") && length <= 256u)
			{
				unsigned char data[256];
				if (!readExact(in, data, length))
					break;
				if (hdr.colorType == 3)
				{
					for (std::uint32_t i = 0; i < length; ++i)
						trns.paletteAlpha[i] = data[i];
				}
				else if (hdr.colorType == 0 && length >= 2u)
				{
					trns.hasKey = true;
					trns.keyR = static_cast<std::uint16_t>((data[0] << 8) | data[1]);
				}
				else if (hdr.colorType == 2 && length >= 6u)
				{
					trns.hasKey = true;
					trns.keyR = static_cast<std::uint16_t>((data[0] << 8) | data[1]);
					trns.keyG = static_cast<std::uint16_t>((data[2] << 8) | data[3]);
					trns.keyB = static_cast<std::uint16_t>((data[4] << 8) | data[5]);
				}
			}
			else
			{
				in.ignore(static_cast<std::streamsize>(length));
				if (!in)
					break;
			}
			unsigned char crc[4];
			if (!readExact(in, crc, 4))
				break;
		}
		if (!gotIdat)
			break;

		std::memset(&strm, 0, sizeof(strm));
		if (inflateInit(&strm) != Z_OK)
			break;
		inflateStarted = true;

		IdatSource source(in, idatLength);
		std::vector<unsigned char> inbuf(4096);
		std::vector<unsigned char> line(rowBytes + 1u);
		std::vector<unsigned char> prev(rowBytes, 0);
		std::vector<unsigned char> rgbaRow(static_cast<std::size_t>(hdr.width) * 4u);
		if (sink == nullptr)
		{
			// nothrow: this build has no exceptions, so a failed 64-256 KB block must
			// become "no image" (a checkerboard / blank sheet), not terminate() (log
			// 72ce6664: the inventory opened with 150 KB free and froze here).
			result.reset(new (std::nothrow) unsigned char[static_cast<std::size_t>(dstW) * dstH * 4u]);
			if (!result)
				break;
		}
		if (scaled)
			std::memset(result.get(), 0, static_cast<std::size_t>(dstW) * dstH * 4u);
		BoxScaler *scaler = scaled ? new BoxScaler(hdr.width, hdr.height, dstW, dstH, result.get()) : nullptr;

		bool rowsOk = true;
		for (std::uint32_t y = 0; y < hdr.height && rowsOk; ++y)
		{
			strm.next_out = line.data();
			strm.avail_out = static_cast<uInt>(rowBytes + 1u);
			while (strm.avail_out > 0)
			{
				if (strm.avail_in == 0)
				{
					std::size_t got = 0;
					if (!source.read(inbuf.data(), inbuf.size(), got) || got == 0)
					{
						rowsOk = false;
						break;
					}
					strm.next_in = inbuf.data();
					strm.avail_in = static_cast<uInt>(got);
				}
				const int status = inflate(&strm, Z_NO_FLUSH);
				if (status == Z_STREAM_END)
				{
					if (strm.avail_out > 0)
						rowsOk = false;
					break;
				}
				if (status != Z_OK)
				{
					rowsOk = false;
					break;
				}
			}
			if (!rowsOk)
				break;
			if (!unfilter(line.data() + 1, prev.data(), rowBytes, bpp, line[0]))
			{
				rowsOk = false;
				break;
			}
			unsigned char *dst = (scaled || sink != nullptr) ? rgbaRow.data()
				: result.get() + static_cast<std::size_t>(y) * hdr.width * 4u;
			rowToRgba(line.data() + 1, hdr.width, hdr.colorType, hdr.depth, palette, trns, dst);
			if (sink != nullptr && !sink(sinkUser, static_cast<int>(y), dst, static_cast<int>(hdr.width), static_cast<int>(hdr.height)))
			{
				rowsOk = false;
				break;
			}
			if (scaled)
				scaler->addRow(y, rgbaRow.data(), hdr.width);
			std::memcpy(prev.data(), line.data() + 1, rowBytes);
		}
		if (scaler != nullptr)
		{
			if (rowsOk)
				scaler->flush();
			delete scaler;
		}
		ok = rowsOk;
	} while (false);

	if (inflateStarted)
		inflateEnd(&strm);

	if (!ok)
	{
		in.clear();
		in.seekg(start);
		return false;
	}
	out = std::move(result);
	outWidth = static_cast<int>(dstW);
	outHeight = static_cast<int>(dstH);
	return true;
}

bool dsiPngDecodeRgba(std::istream &in, int targetWidth, int targetHeight,
                      std::unique_ptr<unsigned char[]> &out, int &outWidth, int &outHeight)
{
	return decodeImpl(in, targetWidth, targetHeight, out, outWidth, outHeight, nullptr, nullptr);
}

bool dsiPngDecodeRows(std::istream &in, DsiPngRowSink sink, void *user)
{
	std::unique_ptr<unsigned char[]> none;
	int w = 0, h = 0;
	return sink != nullptr && decodeImpl(in, 0, 0, none, w, h, sink, user);
}

#endif // DSI_PLATFORM
