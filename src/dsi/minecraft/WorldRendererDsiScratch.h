#pragma once
// The build-only state of a WorldRenderer under its old member names (see
// WorldRenderer::DsiBuildScratch): each use allocates the block on demand.
// Only for code inside WorldRenderer's own member functions; code that must
// not allocate (resets, destruction) goes through dsiScratchPtr directly.
#define dsiStagingMesh (dsiScratch().stagingMesh)
#define dsiStagingMeshFast (dsiScratch().stagingMeshFast)
#define dsiBuildRawBufferFast (dsiScratch().rawBufferFast)
#define dsiBuildFastAcc (dsiScratch().fastAcc)
#define dsiBuildRawBuffer (dsiScratch().rawBuffer)
#define dsiBuildExtraTextureMeshes (dsiScratch().extraTextureMeshes)
#define dsiBuildOpaqueBits (dsiScratch().opaqueBits)
