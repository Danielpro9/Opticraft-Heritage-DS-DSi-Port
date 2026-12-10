// IRQ entry for the sampling profiler (DsiSampleProfiler.cpp).
//
// libnds' dispatcher (interruptDispatcher.s, IntrMain) switches to System mode
// and pushes {old cpsr, lr_sys} before calling a handler. The game runs in
// System mode, so that lr_sys is the interrupted code's own lr: the caller of a
// leaf routine such as a libgcc soft-float helper. Pass a pointer to it.

    .syntax unified
    .arm
    .text
    .align 2
    .global dsiSampleIrqEntry
    .type dsiSampleIrqEntry, %function
dsiSampleIrqEntry:
    add     r0, sp, #4
    ldr     r1, =dsiSampleIrq
    bx      r1
    .size dsiSampleIrqEntry, . - dsiSampleIrqEntry
    .pool
