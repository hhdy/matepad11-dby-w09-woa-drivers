    AREA |.text|, CODE, READONLY
    EXPORT ElishSmc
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