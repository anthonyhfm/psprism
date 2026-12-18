.set noreorder
.text
.globl recomp_test
recomp_test:
 # Dot product [1,2,3,4] . [4,3,2,1] = 20.
 viim.s S000,1
 viim.s S001,2
 viim.s S002,3
 viim.s S003,4
 .word 0xdc00001b # vpfxs [w,z,y,x]
 vmov.q C010,C000
 vdot.q S020,C000,C010
 viim.s S030,22
 vadd.s S020,S020,S030
 vf2iz.s S020,S020,0
 mfv $v0,S020
 jr $ra
 nop
