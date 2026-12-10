#pragma once

// Block light of a freshly generated Nether chunk, straight from its raw block
// array.
//
// Vanilla leaves a Nether chunk dark and lets World::func_48458_a() crawl it:
// Chunk::enqueueRelightChecks() looks at 8 of the chunk's 4096 column-sections
// every time the chunk is visited by the random-tick rotation, reads the six
// neighbours of every air block in them through the world and queues a
// lighting job for each. On a DSi that is 45M emulated instructions a chunk
// (~1.5 s of its CPU, measured on a chunk that ended with five lit cells),
// paid as 15-20 ms of every tick for as long as the player keeps moving (log
// 13b19d9b: "randomBlocks" at 4.5-7.4 ms a frame in the Nether, 0.5-1 in the
// overworld, and back to 0.3 after standing still for a minute) -- and the
// light itself arrived minutes late.
//
// Here the same light is flooded once, level by level, inside the chunk: every
// emitting cell starts at its emission, each level gives its neighbours one
// less (less the neighbour's opacity). Cells are visited once, on two flat
// arrays. What crosses a chunk border is settled when the chunk is populated
// (World::dsiStitchBlockLight()).

#ifdef DSI_PLATFORM

#include <cstddef>
#include <cstdint>
#include <vector>

#include "java/Type.h"

class Chunk;

class DsiChunkBlockLight
{
public:
	// blocks: 32768 ids, index x << 11 | z << 7 | y (the generators' layout).
	void begin();
	// A slice of the work; true once the light is complete. cellBudget is in
	// flood cells (a column scanned for emitters counts as eight).
	bool step(const byte_t *blocks, int_t cellBudget);
	// Writes the light into the chunk's sections (built from the same blocks).
	void apply(Chunk *chunk) const;
	void release();

private:
	std::vector<std::uint8_t> light;      // index y << 8 | z << 4 | x, a section after the other
	std::vector<std::uint16_t> level[16]; // cells that reached each level, in the order they did
	int_t scanColumn = 0;                 // 0..255 while looking for emitters, 256 after
	int_t current = 15;
	std::size_t cursor = 0;
	std::uint32_t sectionLit = 0;         // bit s: section s holds light
};

#endif // DSI_PLATFORM
