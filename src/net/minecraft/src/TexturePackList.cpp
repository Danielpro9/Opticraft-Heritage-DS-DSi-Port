#include "platform/Log.h"
#include "TexturePackList.h"

#include <algorithm>
#include <memory>
#include <cctype>
#if !defined(PS2_PLATFORM) && !defined(WII_PLATFORM) && !defined(DSI_PLATFORM)
#include <filesystem>
#endif
#include <iostream>
#include "TexturePackDefault.h"
#include "TexturePackCustom.h"
#if defined(DSI_PLATFORM)
#include "TexturePackFolder.h"
#include "dsi/minecraft/DsiTexturePackZip.h"
#include <cstring>
#include "java/File.h"
#endif
#include "Minecraft.h"
#include "GameSettings.h"
#include "java/String.h"

#if !defined(PS2_PLATFORM) && !defined(WII_PLATFORM) && !defined(DSI_PLATFORM)
namespace fs = std::filesystem;
#endif

TexturePackList::TexturePackList(Minecraft *minecraft, const std::string &file) :
	mc(minecraft),
	defaultTexturePack(new TexturePackDefault()),
	selectedTexturePack(nullptr)
{
	texturePackDir = file + "/texturepacks";
#if !defined(PS2_PLATFORM) && !defined(WII_PLATFORM) && !defined(DSI_PLATFORM)
	if (!fs::exists(texturePackDir))
	{
		fs::create_directories(texturePackDir);
	}
#endif
#if defined(DSI_PLATFORM)
	// sd:/OptiCraft/texturepacks, made on the first boot so there is a place
	// to drop packs into (a folder each, or a .zip).
	{
		std::unique_ptr<File> directory(File::open(texturePackDir));
		if (directory != nullptr && !directory->exists())
			directory->mkdirs();
	}
#endif
	currentTexturePack = minecraft->gameSettings->skin;
	updateAvailableTexturePacks();
	selectedTexturePack->loadTexturePack();
}

TexturePackList::~TexturePackList()
{
	if (selectedTexturePack != nullptr)
		selectedTexturePack->closeTexturePackFile();
	for (auto &entry : soundPool)
		delete entry.second;
	soundPool.clear();
	availableTexturePacks.clear();
	delete defaultTexturePack;
	defaultTexturePack = nullptr;
	selectedTexturePack = nullptr;
}

bool TexturePackList::setTexturePack(TexturePackBase *texturepackbase)
{
	if (texturepackbase == selectedTexturePack)
	{
		return false;
	}
	else
	{
		selectedTexturePack->closeTexturePackFile();
		currentTexturePack = texturepackbase->texturePackFileName;
		selectedTexturePack = texturepackbase;
		mc->gameSettings->skin = currentTexturePack;
		mc->gameSettings->saveOptions();
		selectedTexturePack->loadTexturePack();
		return true;
	}
}

void TexturePackList::updateAvailableTexturePacks()
{
	std::vector<TexturePackBase*> arraylist;
	selectedTexturePack = nullptr;
	arraylist.push_back(defaultTexturePack);

#if !defined(PS2_PLATFORM) && !defined(WII_PLATFORM) && !defined(DSI_PLATFORM)
	if (fs::exists(texturePackDir) && fs::is_directory(texturePackDir))
	{
		for (const auto &entry : fs::directory_iterator(texturePackDir))
		{
			if (!entry.is_regular_file()) continue;
			std::string filename = entry.path().filename().string();
			const jstring lowerName = String::toLowerCaseJava(jstring(filename));
			if (lowerName.size() < 4 || lowerName.compare(lowerName.size() - 4, 4, ".zip") != 0) continue;

			auto file = entry.path();
			std::string s = filename + ":" + std::to_string(fs::file_size(file)) + ":" + std::to_string(fs::last_write_time(file).time_since_epoch().count());

			try
			{
				auto it = soundPool.find(s);
				if (it == soundPool.end())
				{
					TexturePackCustom *texturepackcustom = new TexturePackCustom(file.string());
					texturepackcustom->texturePackFolder = s;
					soundPool[s] = texturepackcustom;
					texturepackcustom->getTexturePackFolder(mc);
				}
				TexturePackBase *texturepackbase1 = soundPool[s];
				if (texturepackbase1->texturePackFileName == currentTexturePack)
				{
					selectedTexturePack = texturepackbase1;
				}
				arraylist.push_back(texturepackbase1);
			}
			catch (std::exception &ioexception)
			{
				MC_LOG_ERROR("game", "%s\n", ioexception.what());
			}
		}
	}
#endif

#if defined(DSI_PLATFORM)
	// Every folder, .zip and .pak/.pack (assets.pak's format) in texturepacks
	// is a pack (1.2.5 layout:
	// terrain.png, gui/items.png, mob/... at its root). Textures go through
	// the same size and colour reduction as the default ones when they are
	// loaded (RenderEngine), whatever the pack ships.
	{
		std::unique_ptr<File> directory(File::open(texturePackDir));
		if (directory != nullptr && !directory->exists())
			directory->mkdirs();
		if (directory != nullptr && directory->isDirectory())
		{
			for (const std::unique_ptr<File> &entry : directory->listFiles())
			{
				if (entry == nullptr)
					continue;
				const std::string name = entry->getName();
				if (name.empty() || name[0] == '.')
					continue;
				const bool isDirectory = entry->isDirectory();
				const jstring lowerName = String::toLowerCaseJava(jstring(name));
				auto endsWith = [&lowerName](const char *suffix)
				{
					const std::size_t n = std::strlen(suffix);
					return lowerName.size() > n && lowerName.compare(lowerName.size() - n, n, suffix) == 0;
				};
				const bool isZip = !isDirectory && endsWith(".zip");
				const bool isPak = !isDirectory && (endsWith(".pak") || endsWith(".pack"));
				if (!isDirectory && !isZip && !isPak)
					continue;
				const std::string key = name + (isDirectory ? std::string("/") : ":" + std::to_string((long long)entry->length()));
				auto known = soundPool.find(key);
				if (known == soundPool.end())
				{
					const std::string path = texturePackDir + "/" + name;
					TexturePackBase *pack = nullptr;
					if (isDirectory)
					{
						pack = new TexturePackFolder(path);
					}
					else if (isPak)
					{
						DsiTexturePackPak *pak = new DsiTexturePackPak(path, name);
						if (!pak->valid())
						{
							delete pak;
							continue;
						}
						pack = pak;
					}
					else
					{
						DsiTexturePackZip *zip = new DsiTexturePackZip(path, name);
						if (!zip->valid())
						{
							delete zip;
							continue;
						}
						pack = zip;
					}
					pack->texturePackFolder = key;
					pack->getTexturePackFolder(mc);
					known = soundPool.emplace(key, pack).first;
				}
				TexturePackBase *pack = known->second;
				if (pack->texturePackFileName == currentTexturePack)
					selectedTexturePack = pack;
				arraylist.push_back(pack);
			}
		}
	}
#endif

	if (selectedTexturePack == nullptr)
	{
		selectedTexturePack = defaultTexturePack;
	}

	for (auto *tp : availableTexturePacks)
	{
		bool found = false;
		for (auto *tp2 : arraylist)
		{
			if (tp == tp2) { found = true; break; }
		}
		if (!found)
		{
			soundPool.erase(tp->texturePackFolder);
			delete tp;
		}
	}

	availableTexturePacks = arraylist;
}

const std::vector<TexturePackBase*> &TexturePackList::getAvailableTexturePacks() const
{
	return availableTexturePacks;
}

TexturePackBase *TexturePackList::getSelectedTexturePack() const
{
	return selectedTexturePack;
}
