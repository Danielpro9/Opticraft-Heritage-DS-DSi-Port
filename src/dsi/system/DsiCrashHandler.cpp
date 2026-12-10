// DsiCrashHandler.cpp -- real-hardware crash triage.
//
// Motivating evidence: a real-hardware debug.log ended mid-session with no
// warning of any kind -- the last lines were an ordinary world load
// finishing ("worldload end"), then nothing, not even the next ~1s
// heartbeat. MC_LOG_SYNC_WRITES commits every INFO/WARN/ERROR line
// immediately (see Log.h), so that is not a buffering artifact: nothing
// else ran that logged anything before the console stopped responding.
// That shape -- total silence, not a slow decline -- points at a hardware
// exception (an invalid memory access, most likely) rather than the
// gradual heap/VRAM growth memtrend already tracks.
//
// EXCEPTION_VECTOR (nds/exceptions.h) is 0 by default -- "no handler,
// mirror" -- so with nothing installed, a real exception falls through to
// whatever the BIOS does with that, which is exactly this: silent death,
// no trace. libnds already ships the pieces to do better (setExceptionHandler,
// exceptionRegisters[]; see nds/exceptions.h and its own
// defaultExceptionHandler()/guruMeditationDump(), which print the same
// information to a text console). This reuses that same captured state but
// writes it to debug.log instead of the screen: the bottom screen is meant
// to stay flat black in the real game (see DsiBootstrap.cpp), so a console
// dump would never reach anyone, while the log file is the one artifact
// that actually gets sent back after a crash.
#ifdef DSI_PLATFORM
#include "dsi/system/DsiCrashHandler.h"

#include "platform/Log.h"
#include "dsi/DsiEarlyInit.h"
#include "dsi/system/DsiActivity.h"

#include <nds.h>
#include <nds/cpu_asm.h>

#include <cstdint>
#include <cstdio>

const char *volatile g_dsiActivity = "startup";

// Puts a short message on the bottom screen: it stays flat black during play
// (see DsiBootstrap.cpp), so a freeze or crash that only reached debug.log said
// nothing to the person holding the console. Written for the worst moment:
// no printf (its locks may be held by whatever hung), no allocation, the
// hotbar's VRAM bank released and the sub engine put back into plain text mode.
namespace dsierr
{
void putChar(char c) { consolePrintChar(c); }

void putStr(const char *s)
{
	int col = 0;
	for (; *s != '\0'; ++s)
	{
		if (*s == '\n')
		{
			putChar('\n');
			col = 0;
			continue;
		}
		if (col == 31)
		{
			putChar('\n');
			col = 0;
		}
		putChar(*s);
		++col;
	}
	putChar('\n');
}

void putHex(const char *label, unsigned long v)
{
	char line[40];
	int n = 0;
	for (const char *p = label; *p != '\0' && n < 20; ++p)
		line[n++] = *p;
	for (int shift = 28; shift >= 0; shift -= 4)
	{
		const unsigned d = static_cast<unsigned>((v >> shift) & 0xFu);
		line[n++] = static_cast<char>(d < 10 ? '0' + d : 'a' + (d - 10));
	}
	line[n] = '\0';
	putStr(line);
}

void showScreen(const char *title, const char *cause, unsigned long pc, unsigned long lr, bool withAddresses)
{
	vramSetBankH(VRAM_H_LCD); // the bottom hotbar's bank
	videoSetModeSub(MODE_0_2D);
	vramSetBankC(VRAM_C_SUB_BG);
	consoleDemoInit();
	consoleClear();
	putStr(title);
	putStr("");
	putStr("Cause:");
	putStr(cause);
	putStr("");
	putStr("Doing:");
	putStr(g_dsiActivity != nullptr ? g_dsiActivity : "?");
	putStr("");
	if (withAddresses)
	{
		putHex("pc=", pc);
		putHex("lr=", lr);
		putStr("");
	}
	putStr("What to do:");
	putStr("Turn the console off and on.");
	putStr("Send debug.log (SD card)\nand a photo of this screen\nto the developer.");
}
} // namespace dsierr

// libnds stops on its own internal checks through libndsCrash(message): it
// stores the message here and runs an undefined instruction, so the fault
// shows up as "Invalid instruction" with pc inside libndsCrash and the real
// reason ("Unknown FIFO command", ...) was never shown (friend's crash photo,
// build of 16 Nov: pc=libndsCrash+4, lr in the BIOS IRQ dispatcher).
extern "C" const char *exceptionMsg;

namespace
{

// Runs in the context enterException (exceptionHandler.s) sets up: its own
// stack (exceptionStack, top at a fixed address in main RAM), CPU switched
// back to a mode that can run ordinary C/C++, exceptionRegisters[0..15]
// holding r0-r15 as they were at the moment of the fault. Same register
// layout guruMeditationDump() (libnds's own handler) decodes -- pc needs the
// same mode-dependent offset subtracted to point at the faulting
// instruction rather than one or two instructions past it.
void logCrashAndHalt()
{
	const std::uint32_t currentMode = getCPSR() & CPSR_MODE_MASK;
	const std::uint32_t thumbState = *(EXCEPTION_STACK_TOP - 3) & CPSR_FLAG_T;
	const int offset = thumbState ? 2 : 4;
	const std::uint32_t faultPc = static_cast<std::uint32_t>(exceptionRegisters[15]) - offset;

	const char* description = "Unknown error";
	const char* shown = "Unknown error";
	if (currentMode == CPSR_MODE_ABORT)
	{
		description = "Data abort";
		shown = "Invalid memory access";
	}
	else if (currentMode == CPSR_MODE_UNDEFINED)
	{
		description = "Undefined instruction";
		shown = "Invalid instruction";
	}
	{
		const std::uint32_t crashFn = static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(&libndsCrash)) & ~1u;
		if (faultPc >= crashFn && faultPc < crashFn + 16u && exceptionMsg != nullptr)
		{
			static char libMsg[96];
			std::snprintf(libMsg, sizeof(libMsg), "System check: %.70s", exceptionMsg);
			description = libMsg;
			shown = libMsg;
		}
	}
	// Return addresses found on the stack of the faulting mode: the pc of a libnds
	// check is libndsCrash itself and lr is the BIOS IRQ dispatcher, so the real caller
	// is only on the stack. A word counts when it is inside the program image and the
	// instruction before it is a call (Thumb BL pair or ARM BL).
	static char backtrace[64];
	backtrace[0] = '\0';
	int found = 0;
	{
		const std::uint32_t spValue = static_cast<std::uint32_t>(exceptionRegisters[13]);
		// Stay inside the region the stack lives in: main RAM below the DTCM window, or the
		// 16 KB DTCM itself (a read past either end would fault inside this handler).
		const std::uint32_t regionEnd = spValue >= 0x02FF0000u ? 0x02FF8000u : 0x02FF0000u;
		if (spValue >= 0x02000000u && spValue < regionEnd && (spValue & 3u) == 0u)
		{
			const volatile std::uint32_t *stack = reinterpret_cast<const volatile std::uint32_t *>(spValue);
			int len = 0;
			const int words = static_cast<int>((regionEnd - spValue) / 4u);
			for (int i = 0; i < 160 && i < words && found < 4; ++i)
			{
				const std::uint32_t w = stack[i];
				if (w < 0x02000100u || w >= 0x02800000u)
					continue;
				const std::uint32_t a = w & ~1u;
				bool call = false;
				if (w & 1u)
				{
					const std::uint16_t h1 = *reinterpret_cast<const volatile std::uint16_t *>(a - 4u);
					const std::uint16_t h2 = *reinterpret_cast<const volatile std::uint16_t *>(a - 2u);
					call = (h1 & 0xF800u) == 0xF000u && (h2 & 0xE800u) == 0xE800u;
				}
				else
				{
					const std::uint32_t insn = *reinterpret_cast<const volatile std::uint32_t *>(a - 4u);
					call = (insn & 0x0F000000u) == 0x0B000000u;
				}
				if (!call)
					continue;
				len += std::snprintf(backtrace + len, sizeof(backtrace) - static_cast<std::size_t>(len), "%s%08lx",
					found == 0 ? "" : " ", static_cast<unsigned long>(w));
				++found;
			}
		}
	}
	if (found > 0)
	{
		static char withTrace[192];
		std::snprintf(withTrace, sizeof(withTrace), "%s\nbt: %s", shown, backtrace);
		shown = withTrace;
	}
	// First the screen (nothing here can hang), then the log.
	dsierr::showScreen("THE GAME STOPPED", shown, faultPc, static_cast<unsigned long>(exceptionRegisters[14]), true);

#if defined(DSI_NTR_BUILD)
	// Plain-DS build: nobody can read a log that is not there, and a black
	// screen says nothing. Put the fault on the screen first (a photo of it is
	// enough to resolve pc against dist/dsi/OptiCraftDs.sym.gz), then try the log.
	videoSetModeSub(MODE_0_2D);
	vramSetBankC(VRAM_C_SUB_BG);
	consoleDemoInit();
	std::printf("CRASH: %s\npc=%08lx thumb=%d\n", description, (unsigned long)faultPc, thumbState ? 1 : 0);
	std::printf("r0=%08lx r1=%08lx\nr2=%08lx r3=%08lx\n", (unsigned long)exceptionRegisters[0],
		(unsigned long)exceptionRegisters[1], (unsigned long)exceptionRegisters[2], (unsigned long)exceptionRegisters[3]);
	std::printf("r4=%08lx r5=%08lx\nr6=%08lx r7=%08lx\n", (unsigned long)exceptionRegisters[4],
		(unsigned long)exceptionRegisters[5], (unsigned long)exceptionRegisters[6], (unsigned long)exceptionRegisters[7]);
	std::printf("sp=%08lx lr=%08lx\n", (unsigned long)exceptionRegisters[13], (unsigned long)exceptionRegisters[14]);
#endif
	MC_LOG_ERROR("dsi", "*** CRASH: %s at pc=0x%08lx (thumb=%d) ***\n",
		description, (unsigned long)faultPc, thumbState ? 1 : 0);
	MC_LOG_ERROR("dsi", "  r0=%08lx r1=%08lx r2=%08lx r3=%08lx\n",
		(unsigned long)exceptionRegisters[0], (unsigned long)exceptionRegisters[1],
		(unsigned long)exceptionRegisters[2], (unsigned long)exceptionRegisters[3]);
	MC_LOG_ERROR("dsi", "  r4=%08lx r5=%08lx r6=%08lx r7=%08lx\n",
		(unsigned long)exceptionRegisters[4], (unsigned long)exceptionRegisters[5],
		(unsigned long)exceptionRegisters[6], (unsigned long)exceptionRegisters[7]);
	MC_LOG_ERROR("dsi", "  r8=%08lx r9=%08lx r10=%08lx r11=%08lx\n",
		(unsigned long)exceptionRegisters[8], (unsigned long)exceptionRegisters[9],
		(unsigned long)exceptionRegisters[10], (unsigned long)exceptionRegisters[11]);
	MC_LOG_ERROR("dsi", "  r12=%08lx sp=%08lx lr=%08lx pc(raw)=%08lx\n",
		(unsigned long)exceptionRegisters[12], (unsigned long)exceptionRegisters[13],
		(unsigned long)exceptionRegisters[14], (unsigned long)exceptionRegisters[15]);
	if (found > 0)
		MC_LOG_ERROR("dsi", "  call sites on the stack: %s\n", backtrace);
	MC_LOG_ERROR("dsi", "  at-crash heap=%u/%uKB vram=%u/512KB\n",
		(unsigned)(dsiGetHeapCommitted() / 1024u), (unsigned)(dsiGetHeapCeiling() / 1024u),
		(unsigned)(dsiTotalTextureVramBytes() / 1024u));

	// Same reasoning as libnds's own guruMeditationDump(): nothing after an
	// exception can be assumed safe to run (a corrupted return address, a
	// blown stack, ...), so stop here instead of trying to continue or exit
	// cleanly.
	while (true)
	{
	}
}

} // namespace

void dsiInstallCrashHandler()
{
	setExceptionHandler(logCrashAndHalt);
}

#endif // DSI_PLATFORM
