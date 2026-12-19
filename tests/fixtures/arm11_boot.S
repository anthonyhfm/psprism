@ QEMU versatilepb. Set a stack below the 128 MiB limit, enable VFPv2,
@ then report the test status through SYS_EXIT_EXTENDED.
.syntax unified
.arm
.arch armv6k
.fpu vfpv2
.section .text.start,"ax",%progbits
.global _start
_start:
  ldr sp,=0x07f00000
  mrc p15,0,r0,c1,c0,2
  orr r0,r0,#(0xf<<20)
  mcr p15,0,r0,c1,c0,2
  mov r0,#(1<<30)
  vmsr fpexc,r0
  bl arm11_test
  ldr r1,=0x20026
  push {r0}
  push {r1}
  mov r1,sp
  mov r0,#0x20
  svc 0x123456
loop:
  b loop
