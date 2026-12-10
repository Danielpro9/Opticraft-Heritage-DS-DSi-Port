// See DsiSoundFiles.h: playback of the hand-converted sound files only.
#include "dsi/audio/DsiSoundFiles.h"

#include <cstring>
#include <sys/stat.h>

#include "platform/Resources.h"
#include "platform/storage/AssetPak.h"

namespace
{
const int kStep[89] = {
	7, 8, 9, 10, 11, 12, 13, 14, 16, 17, 19, 21, 23, 25, 28, 31, 34, 37, 41, 45, 50, 55, 60, 66, 73, 80,
	88, 97, 107, 118, 130, 143, 157, 173, 190, 209, 230, 253, 279, 307, 337, 371, 408, 449, 494, 544, 598,
	658, 724, 796, 876, 963, 1060, 1166, 1282, 1411, 1552, 1707, 1878, 2066, 2272, 2499, 2749, 3024, 3327,
	3660, 4026, 4428, 4871, 5358, 5894, 6484, 7132, 7845, 8630, 9493, 10442, 11487, 12635, 13899, 15289,
	16818, 18500, 20350, 22385, 24623, 27086, 29794, 32767,
};
const int kIndexAdjust[16] = {-1, -1, -1, -1, 2, 4, 6, 8, -1, -1, -1, -1, 2, 4, 6, 8};
unsigned get16(const std::uint8_t *p) { return p[0] | (p[1] << 8); }
unsigned get32(const std::uint8_t *p) { return get16(p) | (get16(p + 2) << 16); }

bool endsWithWav(const std::string &s)
{
	if (s.size() < 4)
		return false;
	std::string ext = s.substr(s.size() - 4);
	for (char &c : ext)
		c = static_cast<char>(c >= 'A' && c <= 'Z' ? c - 'A' + 'a' : c);
	return ext == ".wav";
}

bool fileExists(const std::string &path)
{
	struct stat st;
	return stat(path.c_str(), &st) == 0 && S_ISREG(st.st_mode);
}

int decodeNibble(int code, int &predictor, int &index)
{
	const int step = kStep[index];
	int delta = step >> 3;
	if (code & 4) delta += step;
	if (code & 2) delta += step >> 1;
	if (code & 1) delta += step >> 2;
	predictor += (code & 8) ? -delta : delta;
	if (predictor > 32767) predictor = 32767;
	if (predictor < -32768) predictor = -32768;
	index += kIndexAdjust[code];
	if (index < 0) index = 0;
	if (index > 88) index = 88;
	return predictor;
}

} // namespace

std::string dsiFindConvertedSound(const std::string &soundUrl)
{
	if (!endsWithWav(soundUrl))
		return std::string();
	// The sound code can ask before any texture lookup has mounted assets.pak: mount it here.
	AssetPak::mountFrom(PlatformResources::baseDir());
	return dsiAudioFileExists(soundUrl) ? soundUrl : std::string();
}

bool dsiAudioFileExists(const std::string &path)
{
	if (AssetPak::isPakPath(path))
		return AssetPak::exists(AssetPak::keyOf(path));
	return fileExists(path);
}

std::FILE *dsiOpenAudioFile(const std::string &path, long *base, long *size)
{
	std::FILE *f = nullptr;
	long entryBase = 0, entrySize = 0;
	if (AssetPak::isPakPath(path))
	{
		std::uint32_t offset = 0, length = 0;
		if (!AssetPak::locate(AssetPak::keyOf(path), &offset, &length))
			return nullptr;
		f = std::fopen(AssetPak::archivePath().c_str(), "rb");
		entryBase = static_cast<long>(offset);
		entrySize = static_cast<long>(length);
	}
	else
	{
		f = std::fopen(path.c_str(), "rb");
		if (f != nullptr)
		{
			std::fseek(f, 0, SEEK_END);
			entrySize = std::ftell(f);
		}
	}
	if (f == nullptr)
		return nullptr;
	if (std::fseek(f, entryBase, SEEK_SET) != 0)
	{
		std::fclose(f);
		return nullptr;
	}
	if (base != nullptr)
		*base = entryBase;
	if (size != nullptr)
		*size = entrySize;
	return f;
}

int dsiDecodeAdpcmBlock(DsiAdpcmDecoder &state, const std::uint8_t *block, int blockBytes, std::int16_t *out)
{
	if (blockBytes < 4)
		return 0;
	int written = 0;
	// Every header after the first only repeats the state the previous block
	// ended in (see DsiSoundFiles.h), so it is read once, then skipped.
	if (!state.primed)
	{
		state.predictor = static_cast<std::int16_t>(get16(block));
		state.index = block[2] > 88 ? 88 : block[2];
		state.primed = true;
		out[written++] = static_cast<std::int16_t>(state.predictor);
	}
	for (int i = 4; i < blockBytes; ++i)
	{
		out[written++] = static_cast<std::int16_t>(decodeNibble(block[i] & 15, state.predictor, state.index));
		out[written++] = static_cast<std::int16_t>(decodeNibble(block[i] >> 4, state.predictor, state.index));
	}
	return written;
}

bool dsiLoadSoundFile(const std::string &path, DsiSoundData &out)
{
	long base = 0, size = 0;
	std::FILE *f = dsiOpenAudioFile(path, &base, &size);
	if (f == nullptr)
		return false;
	std::vector<std::uint8_t> file;
	if (size > 12 && size < 8 * 1024 * 1024)
	{
		file.resize(static_cast<std::size_t>(size));
		if (std::fread(file.data(), 1, file.size(), f) != file.size())
			file.clear();
	}
	std::fclose(f);
	if (file.size() < 12 || std::memcmp(file.data(), "RIFF", 4) != 0 || std::memcmp(file.data() + 8, "WAVE", 4) != 0)
		return false;

	unsigned format = 0, channels = 0, rate = 0, blockAlign = 0, bits = 0;
	const std::uint8_t *data = nullptr;
	std::size_t dataBytes = 0;
	for (std::size_t pos = 12; pos + 8 <= file.size();)
	{
		const std::uint8_t *chunk = file.data() + pos;
		const std::size_t len = get32(chunk + 4);
		if (pos + 8 + len > file.size())
			break;
		if (std::memcmp(chunk, "fmt ", 4) == 0 && len >= 16)
		{
			format = get16(chunk + 8);
			channels = get16(chunk + 10);
			rate = get32(chunk + 12);
			blockAlign = get16(chunk + 20);
			bits = get16(chunk + 22);
		}
		else if (std::memcmp(chunk, "data", 4) == 0)
		{
			data = chunk + 8;
			dataBytes = len;
		}
		pos += 8 + len + (len & 1);
	}
	if (data == nullptr || channels != 1 || rate == 0 || rate > 65535)
		return false;

	out.rate = static_cast<int>(rate);
	out.data.clear();
	if (format == 0x11 && blockAlign >= 8)
	{
		// Keep the first block's header, drop every later one.
		out.adpcm = true;
		out.data.reserve(dataBytes + 4);
		for (std::size_t block = 0; block * blockAlign < dataBytes; ++block)
		{
			const std::uint8_t *b = data + block * blockAlign;
			const std::size_t bytes = std::min<std::size_t>(blockAlign, dataBytes - block * blockAlign);
			if (bytes <= 4)
				break;
			if (block == 0)
				out.data.insert(out.data.end(), b, b + bytes);
			else
				out.data.insert(out.data.end(), b + 4, b + bytes);
		}
	}
	else if (format == 1 && bits == 16)
	{
		out.adpcm = false;
		out.data.assign(data, data + (dataBytes & ~static_cast<std::size_t>(1)));
	}
	else
	{
		return false;
	}
	while (out.data.size() & 3) // the hardware counts length in words
		out.data.push_back(0);
	return out.data.size() > 4;
}
