#pragma once

#include "java/Type.h"

class Chunk;

// A chunk generator that can build one chunk in many small pieces (one
// advanceGenerationTask() call at a time) instead of one atomic provideChunk().
// ChunkProvider drives whichever generator offers this: the overworld's
// ChunkProviderGenerate and, since a Nether chunk took ~0.7 s on a DSi in one
// piece, ChunkProviderHell.
class IncrementalGenerator
{
public:
	virtual ~IncrementalGenerator() = default;

	virtual bool beginGenerationTask(int_t chunkX, int_t chunkZ) = 0;
	virtual bool advanceGenerationTask() = 0;
	virtual void cancelGenerationTask() = 0;
	virtual bool hasGenerationTask() const = 0;
	virtual int_t generationTaskX() const = 0;
	virtual int_t generationTaskZ() const = 0;
	// Name of the stage advanceGenerationTask() is about to run; diagnostic only.
	virtual const char *generationTaskStageName() const = 0;
	// The finished chunk (ownership passes to the caller), or nullptr.
	virtual Chunk *takeGeneratedChunk() = 0;
};
