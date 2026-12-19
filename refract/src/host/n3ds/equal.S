.syntax unified
.arm
.arch armv6k
.text
.balign 4

@ Exact byte equality for live GE textures and palettes. Unlike memcmp, the
@ ordering of the first mismatched byte is irrelevant. Most PSP surfaces and
@ their snapshots are aligned, so compare four words per iteration.
.global psprism_arm11_equal
.type psprism_arm11_equal, %function
psprism_arm11_equal:
    cmp r2, #0
    moveq r0, #1
    bxeq lr
    orr r3, r0, r1
    tst r3, #3
    bne .Ltail
    cmp r2, #16
    blo .Ltail
    push {r4-r10, lr}
.Lblock:
    ldmia r0!, {r3-r6}
    ldmia r1!, {r7-r10}
    cmp r3, r7
    cmpeq r4, r8
    cmpeq r5, r9
    cmpeq r6, r10
    bne .Ldifferent
    sub r2, r2, #16
    cmp r2, #16
    bhs .Lblock
    pop {r4-r10, lr}
    cmp r2, #0
    moveq r0, #1
    bxeq lr
.Ltail:
    ldrb ip, [r0], #1
    ldrb r3, [r1], #1
    cmp ip, r3
    movne r0, #0
    bxne lr
    subs r2, r2, #1
    bne .Ltail
    mov r0, #1
    bx lr
.Ldifferent:
    mov r0, #0
    pop {r4-r10, pc}
.size psprism_arm11_equal, .-psprism_arm11_equal
