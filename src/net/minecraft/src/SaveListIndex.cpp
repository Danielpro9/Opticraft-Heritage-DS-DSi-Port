#include "SaveListIndex.h"

#include <algorithm>
#include <cstdint>
#include <cstring>

#include "platform/Storage.h"

namespace SaveListIndex
{
namespace
{
constexpr std::uint32_t kMagic = 0x58444953u; // "SIDX"
constexpr std::uint32_t kVersion = 1u;

std::string g_baseDir;
std::vector<Entry> g_entries;
bool g_loaded = false;
bool g_dirty = false;

std::string indexPath(const std::string &baseDir)
{
	return PlatformStorage::join(baseDir, "_saveindex.bin");
}

void putU32(std::vector<unsigned char> &out, std::uint32_t v)
{
	for (int i = 0; i < 4; ++i)
		out.push_back(static_cast<unsigned char>(v >> (i * 8)));
}

void putU64(std::vector<unsigned char> &out, std::uint64_t v)
{
	putU32(out, static_cast<std::uint32_t>(v));
	putU32(out, static_cast<std::uint32_t>(v >> 32));
}

void putString(std::vector<unsigned char> &out, const std::string &s)
{
	putU32(out, static_cast<std::uint32_t>(s.size()));
	out.insert(out.end(), s.begin(), s.end());
}

struct Reader
{
	const std::vector<unsigned char> &data;
	std::size_t pos = 0;
	bool ok = true;

	std::uint32_t u32()
	{
		if (pos + 4 > data.size())
		{
			ok = false;
			return 0;
		}
		std::uint32_t v = 0;
		for (int i = 0; i < 4; ++i)
			v |= static_cast<std::uint32_t>(data[pos + i]) << (i * 8);
		pos += 4;
		return v;
	}

	std::uint64_t u64()
	{
		const std::uint64_t lo = u32();
		return lo | (static_cast<std::uint64_t>(u32()) << 32);
	}

	std::string str()
	{
		const std::uint32_t n = u32();
		if (!ok || n > 4096 || pos + n > data.size())
		{
			ok = false;
			return std::string();
		}
		std::string s(reinterpret_cast<const char *>(data.data() + pos), n);
		pos += n;
		return s;
	}
};

void load(const std::string &baseDir)
{
	if (g_loaded && g_baseDir == baseDir)
		return;
	g_baseDir = baseDir;
	g_entries.clear();
	g_loaded = true;
	g_dirty = false;

	std::vector<unsigned char> bytes;
	if (!PlatformStorage::readFile(indexPath(baseDir), bytes))
		return;
	Reader r{bytes};
	if (r.u32() != kMagic || r.u32() != kVersion)
		return;
	const std::uint32_t count = r.u32();
	for (std::uint32_t i = 0; i < count && r.ok; ++i)
	{
		Entry e;
		e.dir = r.str();
		e.name = r.str();
		e.lastPlayed = static_cast<long_t>(r.u64());
		e.gameType = static_cast<int_t>(r.u32());
		e.saveVersion = static_cast<int_t>(r.u32());
		e.hardcore = r.u32() != 0;
		e.seed = static_cast<long_t>(r.u64());
		if (r.ok)
			g_entries.push_back(e);
	}
	if (!r.ok)
		g_entries.clear();
}

void write()
{
	std::vector<unsigned char> out;
	putU32(out, kMagic);
	putU32(out, kVersion);
	putU32(out, static_cast<std::uint32_t>(g_entries.size()));
	for (const Entry &e : g_entries)
	{
		putString(out, e.dir);
		putString(out, e.name);
		putU64(out, static_cast<std::uint64_t>(e.lastPlayed));
		putU32(out, static_cast<std::uint32_t>(e.gameType));
		putU32(out, static_cast<std::uint32_t>(e.saveVersion));
		putU32(out, e.hardcore ? 1u : 0u);
		putU64(out, static_cast<std::uint64_t>(e.seed));
	}
	PlatformStorage::writeFile(indexPath(g_baseDir), out.data(), out.size());
	g_dirty = false;
}
} // namespace

bool lookup(const std::string &baseDir, const std::string &dir, Entry &out)
{
	load(baseDir);
	for (const Entry &e : g_entries)
		if (e.dir == dir)
		{
			out = e;
			return true;
		}
	return false;
}

void store(const std::string &baseDir, const Entry &entry)
{
	load(baseDir);
	for (Entry &e : g_entries)
		if (e.dir == entry.dir)
		{
			e = entry;
			g_dirty = true;
			return;
		}
	g_entries.push_back(entry);
	g_dirty = true;
}

void prune(const std::string &baseDir, const std::vector<std::string> &dirs)
{
	load(baseDir);
	const std::size_t before = g_entries.size();
	g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(),
		[&](const Entry &e) { return std::find(dirs.begin(), dirs.end(), e.dir) == dirs.end(); }),
		g_entries.end());
	if (g_entries.size() != before)
		g_dirty = true;
}

void flush(const std::string &baseDir)
{
	load(baseDir);
	if (g_dirty)
		write();
}

void forget(const std::string &worldDir)
{
	// The index of the saves folder holding `worldDir`, loaded if need be.
	std::string base = worldDir;
	while (!base.empty() && base.back() == '/')
		base.pop_back();
	const std::size_t slash = base.find_last_of('/');
	if (slash == std::string::npos)
		return;
	const std::string dir = base.substr(slash + 1);
	base.resize(slash);
	load(base);
	const std::size_t before = g_entries.size();
	g_entries.erase(std::remove_if(g_entries.begin(), g_entries.end(),
		[&](const Entry &e) { return e.dir == dir; }), g_entries.end());
	if (g_entries.size() != before)
		write();
}
}
