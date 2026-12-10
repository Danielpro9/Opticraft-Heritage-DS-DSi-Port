#ifdef DSI_PLATFORM

#include "platform/Log.h"
#include "platform/storage/PosixFileSystem.h"
#include "dsi/DsiEarlyInit.h"

#include <cstdio>
#include <fat.h>
#include <nds.h>
#if 1 // NitroFS: both builds can carry assets.pak inside the ROM
#include <filesystem.h>
#include <nds/memory.h>
#include <dirent.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>
#include <cstring>
#include <string>
#endif

namespace
{
bool g_storageTried = false;
bool g_storageReady = false;
// NTR (plain DS) build: the game data lives inside the ROM itself (NitroFS,
// "nitro:/assets.pak", appended by tools/pack_ds_rom.py), because on many
// flashcarts / loaders the running ROM cannot reach the card at all. The card,
// when it does mount, is only used for saves and the log.
bool g_nitroTried = false;
bool g_nitroReady = false;
// "sd:/" is the DSi's own SD slot (docs/guides/filesystem.md section 4 in the
// BlocksDS repo), which is what the project brief means by "tarjeta MicroSD" --
// not "fat:/", which is a Slot-1/Slot-2 flashcart's DLDI-patched card. If this
// ever needs to run from a flashcart too, this is the constant to make a
// runtime choice instead of a fixed prefix.
#if defined(DSI_NTR_BUILD)
// A plain DS reaches its card through the flashcart's DLDI driver: "fat:". The
// same ROM launched in DSi mode (TWiLight's default, header unitcode 2) finds
// the DSi's own SD card as "sd:" and its "fat:" is empty, so the prefix is
// chosen at run time -- this is how a DSi tests the DS build with its 4 MB
// memory map and 67 MHz clock, data and saves included.
const char* kSaveDir = "fat:/OptiCraft";
#else
// DSi: sd:/OptiCraftDSi first, then sd:/OptiCraft (chooseDsiSaveDir()).
const char* kSaveDir = "sd:/OptiCraftDSi";
#endif
}

namespace
{
// True when the file at `path` is a ROM whose NitroFS holds our "assets.pak":
// "NitroFS!" right after its FAT and the name in its FNT. The header the loader
// left in RAM is NOT compared: some card menus leave their own there.
bool looksLikeOurRom(const std::string &path)
{
	const int fd = ::open(path.c_str(), O_RDONLY);
	if (fd < 0)
		return false;
	unsigned char head[0x200];
	bool ok = ::read(fd, head, sizeof(head)) == (ssize_t)sizeof(head);
	if (ok)
	{
		auto u32 = [&](int o) {
			return (unsigned)head[o] | ((unsigned)head[o + 1] << 8) | ((unsigned)head[o + 2] << 16) |
				((unsigned)head[o + 3] << 24);
		};
		const unsigned fntOff = u32(0x40), fntSize = u32(0x44), fatOff = u32(0x48), fatSize = u32(0x4c);
		unsigned char magic[8];
		ok = fatOff >= 0x8000 && fatSize > 0 && fntOff >= 0x8000 && fntSize > 0 && fntSize <= 256 &&
			::lseek(fd, fatOff + fatSize, SEEK_SET) >= 0 && ::read(fd, magic, 8) == 8 &&
			std::memcmp(magic, "NitroFS!", 8) == 0;
		if (ok)
		{
			unsigned char fnt[256];
			ok = ::lseek(fd, fntOff, SEEK_SET) >= 0 && ::read(fd, fnt, fntSize) == (ssize_t)fntSize;
			if (ok)
			{
				ok = false;
				for (unsigned i = 0; i + 10 <= fntSize && !ok; ++i)
					ok = std::memcmp(fnt + i, "assets.pak", 10) == 0;
			}
		}
	}
	::close(fd);
	return ok;
}

bool endsWithNds(const char *name)
{
	const std::size_t n = std::strlen(name);
	if (n < 5)
		return false;
	const char *e = name + n - 4;
	return e[0] == '.' && (e[1] | 32) == 'n' && (e[2] | 32) == 'd' && (e[3] | 32) == 's';
}

// Many flashcart kernels start a ROM without telling it where it came from
// (no argv[0]). Look for our own file on the card: root and up to three levels
// of folders, a few hundred directory entries at most.
bool scanForOwnRom(const std::string &dir, int depth, int &budget, std::string &found)
{
	DIR *d = ::opendir(dir.c_str());
	if (!d)
		return false;
	std::string subdirs[24];
	int subCount = 0;
	while (budget > 0)
	{
		const struct dirent *e = ::readdir(d);
		if (!e)
			break;
		--budget;
		if (e->d_name[0] == '.')
			continue;
		if (e->d_type == DT_DIR)
		{
			if (depth > 0 && subCount < 24)
				subdirs[subCount++] = dir + (dir.back() == '/' ? "" : "/") + e->d_name;
		}
		else if (endsWithNds(e->d_name))
		{
			const std::string full = dir + (dir.back() == '/' ? "" : "/") + e->d_name;
			if (looksLikeOurRom(full))
			{
				found = full;
				::closedir(d);
				return true;
			}
		}
	}
	::closedir(d);
	for (int i = 0; i < subCount && budget > 0; ++i)
		if (scanForOwnRom(subdirs[i], depth - 1, budget, found))
			return true;
	return false;
}

// Mounts the ROM's NitroFS from the card (needs FAT up). Never issues raw
// cartridge commands: on a flashcart those can wait forever for a card that is
// not there, which is a black screen.
bool mountRomData()
{
	// The data on the card (<save dir>/assets.pak, user request: the DS ROM
	// ships without it) is read first: the ROM's own NitroFS is not mounted
	// and the card is not searched for the ROM.
	{
		const std::string cardPak = std::string(kSaveDir) + "/assets.pak";
		if (std::FILE *f = std::fopen(cardPak.c_str(), "rb"))
		{
			std::fclose(f);
			MC_LOG_INFO("dsi", "game data: %s (card)\n", cardPak.c_str());
			return false;
		}
	}
	if (__system_argv->argvMagic == ARGV_MAGIC && __system_argv->argc >= 1 && __system_argv->argv[0])
	{
		const std::string path = __system_argv->argv[0];
		if (looksLikeOurRom(path) && nitroFSInit(path.c_str()))
			return true;
	}
#if defined(DSI_NTR_BUILD)
	std::string found;
	int budget = 400;
	if (scanForOwnRom("fat:/", 3, budget, found) || scanForOwnRom("sd:/", 3, budget, found))
		return nitroFSInit(found.c_str());
#endif
	// DSi: launchers there pass argv[0]; without data in this ROM the game
	// reads sd:/OptiCraft/assets.pak instead of searching the card.
	return false;
}
}

#if !defined(DSI_NTR_BUILD)
namespace
{
// The DSi build's folder (user request): the DS build reads <card>/OptiCraft,
// and on a 3DS or a DSi that runs both, one shared folder mixed the two
// builds' assets.pak and saves. Its own folder, OptiCraftDSi, is looked at
// first (FAT names: any case matches); a card that only has the OptiCraft
// one keeps working with it; with neither, OptiCraftDSi is where the game
// says to put the data.
void chooseDsiSaveDir()
{
	static const char *const kDirs[2] = {"sd:/OptiCraftDSi", "sd:/OptiCraft"};
	for (const char *dir : kDirs)
	{
		const std::string base(dir);
		struct stat st;
		if (stat((base + "/assets.pak").c_str(), &st) == 0 ||
			stat((base + "/data/assets/terrain.png").c_str(), &st) == 0 ||
			stat((base + "/data/assets/assets/terrain.png").c_str(), &st) == 0)
		{
			kSaveDir = dir;
			return;
		}
	}
	kSaveDir = kDirs[0];
}
}
#endif

bool dsiEnsureStorage()
{
	if (g_storageTried)
		return g_storageReady;
	g_storageTried = true;

#if defined(DSI_NTR_BUILD)
	if (isDSiMode())
		kSaveDir = "sd:/OptiCraft";
#endif
	MC_LOG_INFO("dsi", "mounting sd card...\n");
	g_storageReady = fatInitDefault();
#if !defined(DSI_NTR_BUILD)
	if (g_storageReady)
		chooseDsiSaveDir();
#endif
	// The game data inside the ROM is read through the card (the ROM file
	// itself); no card, no ROM data -- see mountRomData() for why cartridge
	// commands are not tried. The DSi build carries it too when the build
	// .bat embedded it; otherwise it reads <save dir>/assets.pak.
	if (g_storageReady && !g_nitroTried)
	{
		g_nitroTried = true;
		g_nitroReady = mountRomData();
	}
	if (!g_storageReady)
	{
		MC_LOG_WARN("dsi", "*** fatInitDefault() FAILED -- no SD card ***\n");
		return g_storageReady;
	}

	if (!PlatformStorage::makeDirectories(kSaveDir))
	{
		MC_LOG_WARN("dsi", "could not create %s\n", kSaveDir);
		g_storageReady = false;
		return g_storageReady;
	}

	if (!McLog::openSessionFile(kSaveDir))
		MC_LOG_WARN("dsi", "could not create debug.log in %s\n", kSaveDir);
	MC_LOG_INFO("dsi", "sd card mounted, save dir %s\n", kSaveDir);
	return g_storageReady;
}

bool dsiNitroMounted()
{
	dsiEnsureStorage();
	return g_nitroReady;
}

const char* dsiGetSaveDir()
{
	dsiEnsureStorage();
	return kSaveDir;
}

#endif // DSI_PLATFORM
