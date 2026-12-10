#pragma once

// The plain-DS build compiles most of the game with -fno-exceptions (the
// unwind tables and cleanup code were ~300 KB of its 4 MB); a throw in a
// header those files include becomes a trap there.
#if defined(__cpp_exceptions)
#define MC_THROW(expr) throw expr
#else
#define MC_THROW(expr) __builtin_trap()
#endif
