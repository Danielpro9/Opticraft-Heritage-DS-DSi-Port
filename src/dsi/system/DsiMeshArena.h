#pragma once

#include <cstddef>

// Section meshes (RenderWordVector: compiled GX command lists and their build
// buffers) live in an arena of their own instead of the general heap. They
// come and go in every size from 2 to 70 KB, and among the heap's other
// blocks they left it in pieces: log c14522e4 ended in std::bad_alloc with
// 153 KB free and 40 KB the largest block, and the bottom screen could not
// get its bitmap. In the arena their holes only ever take other meshes, and
// the heap keeps its large blocks for everything else.
//
// Plain DS: a fixed region in .bss. DSi: taken from the heap once, at the
// first mesh. A mesh that does not fit goes to the heap as before.
void *dsiMeshArenaAlloc(std::size_t bytes);
// True when `p` was the arena's (and is now free).
bool dsiMeshArenaFree(void *p);
// Whether a block of `bytes` is free in the arena right now.
bool dsiMeshArenaCanTake(std::size_t bytes);
std::size_t dsiMeshArenaUsedBytes();
std::size_t dsiMeshArenaSizeBytes();
