// DSi full-game entry point. Hardware bring-up lives in DsiBootstrap; game
// code only starts after it is ready. See src/dsi/tools/DsiBringup.cpp for
// the toolchain/hardware smoke test this is NOT -- that one is built
// instead of this file, never alongside it.
#ifdef DSI_PLATFORM

#include "platform/Log.h"
#include "client/Minecraft.h"
#include "java/String.h"
#include "dsi/system/DsiBootstrap.h"
#include "dsi/DsiEarlyInit.h"

#include <exception>
#include <typeinfo>
#include <nds.h>

namespace
{
// An exception that nothing can catch ends here (on the plain DS most of the
// game is built without unwind tables, so a bad_alloc or runtime_error thrown
// from it cannot reach a handler). Without this the console simply powers off
// and the log stops mid-sentence (log 27e5ebef / 96583440). Write what is
// known, then stay up so the screen shows the freeze instead of a blank.
[[noreturn]] void dsiTerminated()
{
	// What was thrown (log 54c99fef: a terminate() with 523 KB free and no out-of-memory line).
	if (std::exception_ptr current = std::current_exception())
	{
		try
		{
			std::rethrow_exception(current);
		}
		catch (const std::exception &e)
		{
			MC_LOG_ERROR("dsi", "terminate(): %s\n", e.what());
		}
		catch (...)
		{
			MC_LOG_ERROR("dsi", "terminate(): exception of an unknown type\n");
		}
	}
	else
		MC_LOG_ERROR("dsi", "terminate(): no active exception (a noexcept function threw, or terminate() was called)\n");
	MC_LOG_ERROR("dsi", "terminate(): uncaught exception; heap inUse=%u KB freeInside=%u KB committed=%u KB / %u KB\n",
		(unsigned)(dsiGetHeapInUse() / 1024u), (unsigned)(dsiGetHeapFreeInside() / 1024u),
		(unsigned)(dsiGetHeapCommitted() / 1024u), (unsigned)(dsiGetHeapCeiling() / 1024u));
	for (;;)
		swiWaitForVBlank();
}
}

int main(int argc, char** argv)
{
	(void)argc;
	(void)argv;

	std::set_terminate(dsiTerminated);
	if (!DsiBootstrap::initialize())
		return 1;

	MC_LOG_INFO("dsi", "handing off to Minecraft::start()\n");
	jstring username = "Player";
	jstring auth = "-";
	Minecraft::start(&username, &auth);
	MC_LOG_INFO("dsi", "Minecraft::start returned; exiting to loader\n");

	DsiBootstrap::shutdown();
	return 0;
}

#endif
