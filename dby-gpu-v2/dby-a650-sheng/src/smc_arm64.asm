; smc_arm64.asm - ARM64 SMCCC primitives for dby-a650-sheng (ARMASM64)
; Exports both A740SmcCall (8-reg array) and ElishSmc (7-reg array)

    AREA |.text|, CODE, READONLY
    EXPORT A740SmcCall
    EXPORT ElishSmc

A740SmcCall PROC
    stp x19, lr, [sp, #-16]!
    mov x19, x0
    ldp x0, x1, [x19, #0]
    ldp x2, x3, [x19, #16]
    ldp x4, x5, [x19, #32]
    ldp x6, x7, [x19, #48]
    smc #0
    stp x0, x1, [x19, #0]
    stp x2, x3, [x19, #16]
    stp x4, x5, [x19, #32]
    stp x6, x7, [x19, #48]
    ldp x19, lr, [sp], #16
    ret
    ENDP

ElishSmc PROC
    stp x19, x20, [sp, #-16]!
    mov x19, x0
    ldp x0, x1, [x19, #0]
    ldp x2, x3, [x19, #16]
    ldp x4, x5, [x19, #32]
    ldr x6,     [x19, #48]
    smc #0
    stp x0, x1, [x19, #0]
    stp x2, x3, [x19, #16]
    stp x4, x5, [x19, #32]
    str x6,     [x19, #48]
    ldp x19, x20, [sp], #16
    ret
    ENDP

    END
