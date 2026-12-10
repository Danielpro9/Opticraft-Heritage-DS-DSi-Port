#pragma once

// A texture pack read straight from a .zip on the SD card.
//
// The DSi build has no zip library (TexturePackCustom needs libzip, which no
// console build links); a pack only needs "find this name, inflate it", and
// zlib's inflate is already here for the chunk files. The archive's central
// directory is read once into a table of 16 bytes an entry (a hash of the
// name, where its data is, its sizes); a texture is inflated into memory when
// the renderer asks for it and handed over as a seekable stream, exactly what
// a loose file gives the PNG decoder. Anything the archive does not hold comes
// from the default assets, as with every pack.

#ifdef DSI_PLATFORM

#include <cstdint>
#include <istream>
#include <memory>
#include <string>
#include <vector>

#include "net/minecraft/src/TexturePackBase.h"

class DsiTexturePackZip : public TexturePackBase
{
public:
	DsiTexturePackZip(const std::string &zipPath, const std::string &fileName);
	~DsiTexturePackZip() override;

	// False when the file is not a zip this reader understands.
	bool valid() const { return !entries.empty(); }

	void getTexturePackFolder(Minecraft *minecraft) override; // reads pack.txt
	void closeTexturePackFile() override;
	std::istream *getResourceAsStream(const std::string &path) override;

private:
	struct Entry
	{
		std::uint32_t nameHash;       // of the name inside the archive, without rootPrefix
		std::uint32_t localOffset;    // of the local file header
		std::uint32_t compressedSize;
		std::uint32_t size;
	};
	bool readDirectory();
	std::istream *archive();
	std::istream *openEntry(const std::string &name);

	std::string zipPath;
	std::string rootPrefix; // "MyPack/" when the pack was zipped inside a folder
	std::vector<Entry> entries;
	std::unique_ptr<std::istream> stream; // kept open while the pack is in use
};

// A texture pack shipped as a .pak/.pack -- the same archive format as the
// game's own assets.pak (tools/make_asset_pak.py), read through PakArchive:
// its table is in memory, an entry is one read. Keys either at the pack's
// root ("terrain.png", "gui/items.png") or under "assets/" as in assets.pak.
class DsiTexturePackPak : public TexturePackBase
{
public:
	DsiTexturePackPak(const std::string &pakPath, const std::string &fileName);
	~DsiTexturePackPak() override;

	bool valid() const;

	void getTexturePackFolder(Minecraft *minecraft) override; // reads pack.txt
	void closeTexturePackFile() override;
	std::istream *getResourceAsStream(const std::string &path) override;

private:
	std::istream *openEntry(const std::string &name);

	std::string pakPath;
	std::unique_ptr<class PakArchive> archive;
};

// The pack classes tell the texture reader which resource a stream they hand
// out is, so RenderEngine::readTextureImage() can hold a pack's texture to
// the size of the default one (see dsiPackTextureTargetSize() there).
void dsiNotePackStream(const std::istream *stream, const std::string &path);
bool dsiTakePackStreamPath(const std::istream *stream, std::string &path);

#endif // DSI_PLATFORM
