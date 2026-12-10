// Soft-float comparisons: __aeabi_fcmp{eq,lt,le,ge,gt} and the double ones.
//
// libgcc's go __aeabi_fcmplt -> __aeabi_cfcmpeq -> __cmpsf2: three calls,
// two stack frames, ~25 instructions a compare, and every float `<` in the
// game is one (the mob tick alone made ~30 a tick). These give the same
// answer in 12-16 register-only instructions:
//   - a NaN on either side: false (0) for every one of them;
//   - +0 and -0 equal;
//   - otherwise the bit patterns order like the values once a negative one
//     has its magnitude bits inverted (x ^ 0x7FFFFFFF), as signed integers.
// The libgcc copies are weakened in Makefile.game so these are the ones
// linked; everything else in those libgcc objects (__cmpsf2, the cf* forms)
// stays as it was.

    .syntax unified
    .arm

// ---- float: r0 = a, r1 = b ----
// NaN: (x << 1) > 0xFF000000. Both zero: ((a | b) << 1) == 0.
.macro FCMP_PROLOGUE equal_result
    mov     r2, r0, lsl #1
    mov     r3, r1, lsl #1
    cmp     r2, #0xFF000000
    cmpls   r3, #0xFF000000
    movhi   r0, #0
    bxhi    lr
    orrs    ip, r2, r3
    moveq   r0, #\equal_result
    bxeq    lr
    mov     ip, r0, asr #31
    eor     r0, r0, ip, lsr #1
    mov     ip, r1, asr #31
    eor     r1, r1, ip, lsr #1
    cmp     r0, r1
.endm

    .section .itcm.text.dsifastfcmp, "ax", %progbits
    .align 2

    .global __aeabi_fcmplt
    .type __aeabi_fcmplt, %function
__aeabi_fcmplt:
    FCMP_PROLOGUE 0
    movlt   r0, #1
    movge   r0, #0
    bx      lr
    .size __aeabi_fcmplt, . - __aeabi_fcmplt

    .global __aeabi_fcmple
    .type __aeabi_fcmple, %function
__aeabi_fcmple:
    FCMP_PROLOGUE 1
    movle   r0, #1
    movgt   r0, #0
    bx      lr
    .size __aeabi_fcmple, . - __aeabi_fcmple

    .global __aeabi_fcmpge
    .type __aeabi_fcmpge, %function
__aeabi_fcmpge:
    FCMP_PROLOGUE 1
    movge   r0, #1
    movlt   r0, #0
    bx      lr
    .size __aeabi_fcmpge, . - __aeabi_fcmpge

    .global __aeabi_fcmpgt
    .type __aeabi_fcmpgt, %function
__aeabi_fcmpgt:
    FCMP_PROLOGUE 0
    movgt   r0, #1
    movle   r0, #0
    bx      lr
    .size __aeabi_fcmpgt, . - __aeabi_fcmpgt

    .global __aeabi_fcmpeq
    .type __aeabi_fcmpeq, %function
__aeabi_fcmpeq:
    FCMP_PROLOGUE 1
    moveq   r0, #1
    movne   r0, #0
    bx      lr
    .size __aeabi_fcmpeq, . - __aeabi_fcmpeq

// ---- double: a = r1:r0 (high:low), b = r3:r2 ----
// NaN: (hi << 1) >= 0xFFE00000 with any mantissa bit set, i.e. adding
// 0x00200000 to (hi << 1) carries and leaves a non-zero remainder or low word.
// Both zero: (a.lo | a.hi << 1 | b.lo | b.hi << 1) == 0.
.macro DCMP_PROLOGUE equal_result
    mov     ip, r1, lsl #1
    adds    ip, ip, #0x00200000
    bcc     1f
    orrs    ip, ip, r0
    movne   r0, #0
    bxne    lr
1:
    mov     ip, r3, lsl #1
    adds    ip, ip, #0x00200000
    bcc     2f
    orrs    ip, ip, r2
    movne   r0, #0
    bxne    lr
2:
    orr     ip, r0, r1, lsl #1
    orr     ip, ip, r2
    orrs    ip, ip, r3, lsl #1
    moveq   r0, #\equal_result
    bxeq    lr
    mov     ip, r1, asr #31
    eor     r0, r0, ip
    eor     r1, r1, ip, lsr #1
    mov     ip, r3, asr #31
    eor     r2, r2, ip
    eor     r3, r3, ip, lsr #1
.endm

    .text
    .align 2

    .global __aeabi_dcmplt
    .type __aeabi_dcmplt, %function
__aeabi_dcmplt:
    DCMP_PROLOGUE 0
    subs    ip, r0, r2
    sbcs    ip, r1, r3
    movlt   r0, #1
    movge   r0, #0
    bx      lr
    .size __aeabi_dcmplt, . - __aeabi_dcmplt

    .global __aeabi_dcmpge
    .type __aeabi_dcmpge, %function
__aeabi_dcmpge:
    DCMP_PROLOGUE 1
    subs    ip, r0, r2
    sbcs    ip, r1, r3
    movge   r0, #1
    movlt   r0, #0
    bx      lr
    .size __aeabi_dcmpge, . - __aeabi_dcmpge

    .global __aeabi_dcmpgt
    .type __aeabi_dcmpgt, %function
__aeabi_dcmpgt:
    DCMP_PROLOGUE 0
    subs    ip, r2, r0
    sbcs    ip, r3, r1
    movlt   r0, #1
    movge   r0, #0
    bx      lr
    .size __aeabi_dcmpgt, . - __aeabi_dcmpgt

    .global __aeabi_dcmple
    .type __aeabi_dcmple, %function
__aeabi_dcmple:
    DCMP_PROLOGUE 1
    subs    ip, r2, r0
    sbcs    ip, r3, r1
    movge   r0, #1
    movlt   r0, #0
    bx      lr
    .size __aeabi_dcmple, . - __aeabi_dcmple

    .global __aeabi_dcmpeq
    .type __aeabi_dcmpeq, %function
__aeabi_dcmpeq:
    DCMP_PROLOGUE 1
    cmp     r1, r3
    cmpeq   r0, r2
    moveq   r0, #1
    movne   r0, #0
    bx      lr
    .size __aeabi_dcmpeq, . - __aeabi_dcmpeq
