#ifdef DSI_PLATFORM

#include "dsi/minecraft/DsiTexturePackZip.h"

#include <cstring>
#include <sstream>

#include <zlib.h>

#include "java/File.h"
#include "platform/Log.h"
#include "platform/storage/PakArchive.h"

namespace
{
const std::istream *g_notedStream = nullptr;
std::string g_notedPath;

std::uint32_t hashName(const char *text, std::size_t length)
{
	std::uint32_t hash = 2166136261u;
	for (std::size_t n = 0; n < length; ++n)
		hash = (hash ^ static_cast<std::uint8_t>(text[n])) * 16777619u;
	return hash;
}

std::uint32_t le16(const unsigned char *p) { return p[0] | (p[1] << 8); }
std::uint32_t le32(const unsigned char *p)
{
	return p[0] | (p[1] << 8) | (p[2] << 16) | (static_cast<std::uint32_t>(p[3]) << 24);
}

bool readAt(std::istream &in, std::uint32_t offset, void *out, std::size_t length)
{
	in.clear();
	in.seekg(static_cast<std::streamoff>(offset), std::ios::beg);
	in.read(static_cast<char *>(out), static_cast<std::streamsize>(length));
	return static_cast<std::size_t>(in.gcount()) == length;
}

// Larger than any texture a 1.2.5 pack has a use for here (a 512x512 atlas is
// a few hundred KB); keeps a stray huge file from taking the heap.
constexpr std::uint32_t kMaxEntryBytes = 2u * 1024u * 1024u;
constexpr std::uint32_t kMaxDirectoryBytes = 512u * 1024u;
}

void dsiNotePackStream(const std::istream *stream, const std::string &path)
{
	g_notedStream = stream;
	g_notedPath = path;
}

bool dsiTakePackStreamPath(const std::istream *stream, std::string &path)
{
	if (stream == nullptr || stream != g_notedStream)
		return false;
	path = g_notedPath;
	g_notedStream = nullptr;
	return true;
}

DsiTexturePackZip::DsiTexturePackZip(const std::string &zipPathValue, const std::string &fileName)
	: zipPath(zipPathValue)
{
	texturePackFileName = fileName;
	if (!readDirectory())
	{
		entries.clear();
		MC_LOG_WARN("dsi", "texture pack '%s': not a readable zip\n", fileName.c_str());
	}
	stream.reset();
}

DsiTexturePackZip::~DsiTexturePackZip() = default;

std::istream *DsiTexturePackZip::archive()
{
	if (stream == nullptr)
	{
		std::unique_ptr<File> file(File::open(zipPath));
		if (file != nullptr && file->exists() && file->isFile())
			stream.reset(file->toStreamIn());
	}
	return stream.get();
}

void DsiTexturePackZip::closeTexturePackFile()
{
	stream.reset();
}

bool DsiTexturePackZip::readDirectory()
{
	std::istream *in = archive();
	if (in == nullptr || !*in)
		return false;
	in->seekg(0, std::ios::end);
	const std::streamoff fileSize = in->tellg();
	if (fileSize < 22)
		return false;

	// The end-of-central-directory record: the last 22 bytes, or further back
	// when the archive carries a comment.
	const std::uint32_t tailSize = fileSize < 4096 ? static_cast<std::uint32_t>(fileSize) : 4096u;
	std::vector<unsigned char> tail(tailSize);
	if (!readAt(*in, static_cast<std::uint32_t>(fileSize) - tailSize, tail.data(), tailSize))
		return false;
	int record = -1;
	for (int n = static_cast<int>(tailSize) - 22; n >= 0; --n)
	{
		if (tail[n] == 0x50 && tail[n + 1] == 0x4b && tail[n + 2] == 0x05 && tail[n + 3] == 0x06)
		{
			record = n;
			break;
		}
	}
	if (record < 0)
		return false;
	const std::uint32_t entryCount = le16(&tail[record + 10]);
	const std::uint32_t directorySize = le32(&tail[record + 12]);
	const std::uint32_t directoryOffset = le32(&tail[record + 16]);
	if (entryCount == 0 || directorySize == 0 || directorySize > kMaxDirectoryBytes)
		return false;

	std::vector<unsigned char> directory(directorySize);
	if (!readAt(*in, directoryOffset, directory.data(), directorySize))
		return false;

	// Two passes over the directory: where the pack's root is (a pack zipped
	// from outside its folder has every name under "Folder/"), then the table.
	rootPrefix.clear();
	{
		std::size_t best = std::string::npos;
		std::uint32_t at = 0;
		for (std::uint32_t n = 0; n < entryCount && at + 46 <= directorySize; ++n)
		{
			const unsigned char *header = &directory[at];
			if (le32(header) != 0x02014b50u)
				break;
			const std::uint32_t nameLength = le16(header + 28);
			if (at + 46 + nameLength > directorySize)
				break;
			const char *name = reinterpret_cast<const char *>(header + 46);
			static const char *const kMarkers[] = {"terrain.png", "pack.txt", "gui/items.png"};
			for (const char *marker : kMarkers)
			{
				const std::size_t markerLength = std::strlen(marker);
				if (nameLength >= markerLength &&
					std::memcmp(name + nameLength - markerLength, marker, markerLength) == 0)
				{
					const std::size_t prefixLength = nameLength - markerLength;
					if ((prefixLength == 0 || name[prefixLength - 1] == '/') && prefixLength < best)
					{
						best = prefixLength;
						rootPrefix.assign(name, prefixLength);
					}
				}
			}
			at += 46 + nameLength + le16(header + 30) + le16(header + 32);
		}
	}

	entries.clear();
	entries.reserve(entryCount);
	std::uint32_t at = 0;
	for (std::uint32_t n = 0; n < entryCount && at + 46 <= directorySize; ++n)
	{
		const unsigned char *header = &directory[at];
		if (le32(header) != 0x02014b50u)
			break;
		const std::uint32_t method = le16(header + 10);
		const std::uint32_t compressedSize = le32(header + 20);
		const std::uint32_t size = le32(header + 24);
		const std::uint32_t nameLength = le16(header + 28);
		if (at + 46 + nameLength > directorySize)
			break;
		const char *name = reinterpret_cast<const char *>(header + 46);
		const bool underRoot = nameLength > rootPrefix.size() &&
			std::memcmp(name, rootPrefix.data(), rootPrefix.size()) == 0;
		// Stored or deflated files only; a directory entry ends in '/'.
		if (underRoot && (method == 0 || method == 8) && name[nameLength - 1] != '/' &&
			size > 0 && size <= kMaxEntryBytes && compressedSize <= kMaxEntryBytes)
		{
			Entry entry;
			entry.nameHash = hashName(name + rootPrefix.size(), nameLength - rootPrefix.size());
			entry.localOffset = le32(header + 42);
			entry.compressedSize = compressedSize;
			entry.size = size;
			entries.push_back(entry);
		}
		at += 46 + nameLength + le16(header + 30) + le16(header + 32);
	}
	entries.shrink_to_fit();
	MC_LOG_INFO("dsi", "texture pack '%s': %u files (root '%s')\n", texturePackFileName.c_str(),
		(unsigned)entries.size(), rootPrefix.c_str());
	return !entries.empty();
}

std::istream *DsiTexturePackZip::openEntry(const std::string &name)
{
	const std::uint32_t hash = hashName(name.data(), name.size());
	for (const Entry &entry : entries)
	{
		if (entry.nameHash != hash)
			continue;
		std::istream *in = archive();
		if (in == nullptr)
			return nullptr;
		unsigned char local[30];
		if (!readAt(*in, entry.localOffset, local, sizeof(local)) || le32(local) != 0x04034b50u)
			continue;
		const std::uint32_t method = le16(local + 8);
		const std::uint32_t nameLength = le16(local + 26);
		const std::uint32_t extraLength = le16(local + 28);
		// The name itself, in case two names share a hash.
		const std::string expected = rootPrefix + name;
		if (nameLength != expected.size())
			continue;
		std::string stored(nameLength, '\0');
		in->read(&stored[0], static_cast<std::streamsize>(nameLength));
		if (static_cast<std::uint32_t>(in->gcount()) != nameLength || stored != expected)
			continue;
		in->seekg(static_cast<std::streamoff>(extraLength), std::ios::cur);

		std::string data(entry.size, '\0');
		if (method == 0)
		{
			in->read(&data[0], static_cast<std::streamsize>(entry.size));
			if (static_cast<std::uint32_t>(in->gcount()) != entry.size)
				return nullptr;
		}
		else
		{
			z_stream inflater;
			std::memset(&inflater, 0, sizeof(inflater));
			if (inflateInit2(&inflater, -MAX_WBITS) != Z_OK)
				return nullptr;
			inflater.next_out = reinterpret_cast<Bytef *>(&data[0]);
			inflater.avail_out = entry.size;
			unsigned char chunk[2048];
			std::uint32_t left = entry.compressedSize;
			int result = Z_OK;
			while (result == Z_OK && left > 0)
			{
				const std::uint32_t want = left < sizeof(chunk) ? left : static_cast<std::uint32_t>(sizeof(chunk));
				in->read(reinterpret_cast<char *>(chunk), static_cast<std::streamsize>(want));
				const std::uint32_t got = static_cast<std::uint32_t>(in->gcount());
				if (got == 0)
					break;
				left -= got;
				inflater.next_in = chunk;
				inflater.avail_in = got;
				result = inflate(&inflater, Z_NO_FLUSH);
			}
			const bool complete = result == Z_STREAM_END || (result == Z_OK && inflater.avail_out == 0);
			inflateEnd(&inflater);
			if (!complete || inflater.total_out != entry.size)
			{
				MC_LOG_WARN("dsi", "texture pack '%s': '%s' did not inflate\n", texturePackFileName.c_str(), name.c_str());
				return nullptr;
			}
		}
		return new std::istringstream(std::move(data), std::ios::in | std::ios::binary);
	}
	return nullptr;
}

void DsiTexturePackZip::getTexturePackFolder(Minecraft *minecraft)
{
	(void)minecraft;
	firstDescriptionLine.clear();
	secondDescriptionLine.clear();
	std::unique_ptr<std::istream> description(openEntry("pack.txt"));
	if (description != nullptr)
	{
		std::string line;
		if (std::getline(*description, line))
			firstDescriptionLine = line.substr(0, 34);
		if (std::getline(*description, line))
			secondDescriptionLine = line.substr(0, 34);
	}
	stream.reset();
}

std::istream *DsiTexturePackZip::getResourceAsStream(const std::string &path)
{
	const std::string name = !path.empty() && path[0] == '/' ? path.substr(1) : path;
	if (std::istream *found = openEntry(name))
	{
		dsiNotePackStream(found, path);
		return found;
	}
	return TexturePackBase::getResourceAsStream(path);
}

DsiTexturePackPak::DsiTexturePackPak(const std::string &pakPathValue, const std::string &fileName)
	: pakPath(pakPathValue), archive(new PakArchive())
{
	texturePackFileName = fileName;
	if (!archive->open(pakPath))
		MC_LOG_WARN("dsi", "texture pack '%s': not a readable pak\n", fileName.c_str());
}

DsiTexturePackPak::~DsiTexturePackPak() = default;

bool DsiTexturePackPak::valid() const
{
	return archive != nullptr && archive->isOpen() && archive->entryCount() > 0;
}

void DsiTexturePackPak::closeTexturePackFile()
{
	// The table stays in memory; PakArchive keeps one handle for reads.
}

std::istream *DsiTexturePackPak::openEntry(const std::string &name)
{
	if (!valid())
		return nullptr;
	const PakArchive::Entry *entry = archive->find(name);
	if (entry == nullptr)
		entry = archive->find("assets/" + name);
	if (entry == nullptr || entry->size == 0 || entry->size > kMaxEntryBytes)
		return nullptr;
	std::string data(entry->size, '\0');
	if (!archive->read(*entry, 0, &data[0], entry->size))
		return nullptr;
	return new std::istringstream(std::move(data), std::ios::in | std::ios::binary);
}

void DsiTexturePackPak::getTexturePackFolder(Minecraft *minecraft)
{
	(void)minecraft;
	firstDescriptionLine.clear();
	secondDescriptionLine.clear();
	std::unique_ptr<std::istream> description(openEntry("pack.txt"));
	if (description != nullptr)
	{
		std::string line;
		if (std::getline(*description, line))
			firstDescriptionLine = line.substr(0, 34);
		if (std::getline(*description, line))
			secondDescriptionLine = line.substr(0, 34);
	}
}

std::istream *DsiTexturePackPak::getResourceAsStream(const std::string &path)
{
	const std::string name = !path.empty() && path[0] == '/' ? path.substr(1) : path;
	if (std::istream *found = openEntry(name))
	{
		dsiNotePackStream(found, path);
		return found;
	}
	return TexturePackBase::getResourceAsStream(path);
}

#endif // DSI_PLATFORM
