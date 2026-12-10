#pragma once

#include "MapGenBase.h"
#include "platform/PlatformTuning.h"

#include <cstdint>
#include <vector>

#if PLATFORM_FLOAT_CAVE_GENERATION
using MapGenCavesHellReal = float;
#else
using MapGenCavesHellReal = double;
#endif

// net.minecraft.src.MapGenCavesHell
class MapGenCavesHell : public MapGenBase
{
public:
	MapGenCavesHell();

protected:
	void generateChunk(World *world, int_t i, int_t j, int_t k, int_t l, byte_t abyte0[]) override;

private:
#if PLATFORM_DSI
	// Recorded caves, as MapGenCaves does for the overworld. A cave system's
	// path never reads the chunk it is carved into, yet every target chunk
	// walked all the tunnels of the 49 source columns around it again: the
	// soft-float turns, the random draws, then a per-voxel float test for the
	// carving (~3.7M of an emulated Nether chunk's instructions, single steps
	// of 20-50 ms in log 83c24977). Each source column is now walked once,
	// in fixed point, into a list of nodes in 1/1024 of a block, and a target
	// chunk replays the nodes that reach it with integer tests.
	//
	// Against the float code this replaces on DSi: a tunnel is recorded whole
	// (the old "cannot reach this chunk any more" abort also changed which
	// random numbers later tunnels of the column drew, so the same cave came
	// out differently from one target chunk to the next), and the ellipsoid
	// test is on the quantised values. Caves keep their sizes and count; they
	// are not block-for-block the ones the float build carved.
	struct DsiCaveNode
	{
		std::int32_t x, y, z;          // centre, 1/1024 block; x and z from the source column's corner
		std::int16_t radius, vertical; // 1/1024 block
	};
	struct DsiCaveSource
	{
		int_t sourceX = 0, sourceZ = 0;
		bool valid = false;
		unsigned lastUse = 0;
		std::vector<DsiCaveNode> nodes;
	};
	enum { kDsiCaveSources = 64 }; // a target reads 49; its neighbour shares 42 of them
	DsiCaveSource dsiSources[kDsiCaveSources];
	unsigned dsiSourceClock = 0;
	bool dsiSourcesSeedValid = false;
	long_t dsiSourcesSeed = 0;
	DsiCaveSource &dsiSourceFor(int_t sourceX, int_t sourceZ);
	void dsiRecordRoom(std::vector<DsiCaveNode> &nodes, std::int32_t x, std::int32_t y, std::int32_t z,
		std::int32_t width, std::int32_t yaw, std::int32_t pitch, int_t startStep, int_t endStep, int verticalShift);
	void dsiReplay(const DsiCaveSource &source, int_t chunkX, int_t chunkZ, byte_t blocks[]);
#endif
	void generateCaveNode(int_t i, int_t j, byte_t abyte0[], MapGenCavesHellReal x, MapGenCavesHellReal y, MapGenCavesHellReal z);
	void generateCaveRoom(int_t i, int_t j, byte_t abyte0[], MapGenCavesHellReal x, MapGenCavesHellReal y, MapGenCavesHellReal z,
		float width, float yaw, float pitch, int_t startStep, int_t endStep, MapGenCavesHellReal verticalScale);
};
