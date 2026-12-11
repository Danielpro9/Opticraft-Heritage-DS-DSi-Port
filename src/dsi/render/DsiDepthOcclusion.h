#pragma once

#include <cstdint>

// Software depth-based occlusion culling for terrain sections, all integer.
//
// Each frame, sections are visited nearest first. A section is first TESTED
// against a small CPU depth buffer (its box's screen rectangle, at the box's
// NEAREST depth: hidden only when every pixel of that rectangle already holds
// something nearer), and, if it is still visible, its OCCLUDERS -- boxes of
// solid opaque cubes found when its mesh was published -- are DRAWN into the
// buffer at their FARTHEST depth, over only the pixels the box covers
// completely. Both halves round towards "visible", so a section is only ever
// hidden when solid terrain really stands in front of all of it: the result
// never differs from drawing it (no false occlusion), it only skips work.
//
// Only opaque full cubes ever become occluders (the section's dsiBuildOpaque
// bits): never glass, leaves, water, slabs, stairs, fences or entities.
namespace DsiDepthOcclusion
{
	// 128x64 on both consoles (user request: the DSi used 128x96): fewer,
	// taller pixels, a third less to clear, draw and test each frame.
	constexpr int kWidth = 128;
	constexpr int kHeight = 64;

	// Occluder boxes per section (packed, see packBox()).
	constexpr int kMaxOccludersPerSection = 24;

	// Box in section-local 2-block cells: origin (0-7 each) and size-1 (0-7).
	inline std::uint32_t packBox(int x0, int y0, int z0, int sx, int sy, int sz)
	{
		return static_cast<std::uint32_t>(x0 | y0 << 3 | z0 << 6 | (sx - 1) << 9 | (sy - 1) << 12 | (sz - 1) << 15);
	}

	// Extracts a section's occluder boxes from its opacity bits (16x16x16,
	// cell index (y << 8) | (z << 4) | x, as dsiBuildOpaqueBits). Returns the
	// count written to out (at most kMaxOccludersPerSection), largest first.
	int buildOccluders(const std::uint64_t *opaqueBits64, std::uint32_t *out);

	// Starts a frame. modelView / projection are the column-major matrices the
	// frustum was built from, eye the world position terrain is drawn
	// relative to. False when the matrices are not a plain perspective view
	// (then nothing may be culled this frame).
	bool beginFrame(const float *modelView, const float *projection, double eyeX, double eyeY, double eyeZ);

	// Everything the frame's tests and draws read from the matrices and the
	// eye: the fixed-point transform beginFrame() derives from them. Two
	// frames with equal keys (and the same sections and occluders) give the
	// same answer bit for bit, however their float inputs differ (view
	// bobbing settling leaves changes far below the Q12 steps every frame).
	struct FrameKey
	{
		std::int32_t r[9], t[3], base[3], kx, ky;
		bool operator==(const FrameKey &o) const;
	};
	// The key of the frame beginFrame() last started (valid only after a
	// beginFrame() that returned true).
	const FrameKey &frameKey();
	// The key beginFrame() would set up for these inputs, without touching
	// the buffer; false where beginFrame() would return false.
	bool computeFrameKey(const float *modelView, const float *projection, double eyeX, double eyeY, double eyeZ,
		FrameKey &key);

	// World-space integer box [min, max] (block corners).
	bool testBoxVisible(int minX, int minY, int minZ, int maxX, int maxY, int maxZ);
	void drawOccluder(int minX, int minY, int minZ, int maxX, int maxY, int maxZ);
	// Whether any of the box can reach the buffer's view cone (tests).
	bool boxInView(int minX, int minY, int minZ, int maxX, int maxY, int maxZ);

	// Per-frame counters for the perf log.
	struct Stats
	{
		int tested = 0;
		int hidden = 0;
		int occluders = 0;
		int pixels = 0;
		int edgeLines = 0;
		int parts = 0;
	};
	Stats &stats();

	// For tests: the raw buffer (kWidth * kHeight, 127 = empty).
	const std::uint8_t *depthBuffer();
	// For tests: depth code of a view distance (blocks), as the buffer stores
	// it for an occluder at that distance.
	int occluderDepthCode(double viewDistance);
}
