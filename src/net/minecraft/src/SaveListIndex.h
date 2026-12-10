#pragma once

#include <string>
#include <vector>

#include "java/Type.h"

// What the world list shows for each save, kept in one small file next to the
// saves (<saves>/_saveindex.bin) so opening the list does not have to open,
// inflate and parse every world's level.dat. On an SD card that is ~100 ms a
// world, and the list grows with every world created: logs from Oct 23 to
// Oct 30 show "Play Game" going from 1.8 s to 4 s.
//
// An entry is dropped whenever this game rewrites, renames or deletes that
// world (forget()), and a world directory with no entry is read from its
// level.dat and added; directories that disappeared are pruned.
namespace SaveListIndex
{
struct Entry
{
	std::string dir;
	std::string name;
	long_t lastPlayed = 0;
	int_t gameType = 0;
	int_t saveVersion = 0;
	bool hardcore = false;
	long_t seed = 0;
};

// Loads the index of `baseDir` if it is not the one held already.
bool lookup(const std::string &baseDir, const std::string &dir, Entry &out);
void store(const std::string &baseDir, const Entry &entry);
// Keeps only the entries whose directory is in `dirs`.
void prune(const std::string &baseDir, const std::vector<std::string> &dirs);
// Writes the index if store()/prune() changed it.
void flush(const std::string &baseDir);
// `worldDir` is the full path of a world directory; its entry goes and the file
// is rewritten at once.
void forget(const std::string &worldDir);
}
