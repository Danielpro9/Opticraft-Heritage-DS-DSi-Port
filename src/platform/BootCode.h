#pragma once

// Plain DS (4 MB): functions that run once while the game starts (the block, item, biome,
// recipe and entity registries, Minecraft::startGame) are linked into their own section,
// "dsiboot". Once startGame() has returned, that code is never executed again, and
// dsiReclaimBootCode() (DsiHeapProfile.cpp) hands its memory to a pool of 4 KB pages
// that chunk sections are allocated from. Only for functions with no caller after boot.
#if defined(DSI_NTR_BUILD)
#define DSI_BOOT_CODE __attribute__((noinline, section("dsiboot")))
#else
#define DSI_BOOT_CODE
#endif
