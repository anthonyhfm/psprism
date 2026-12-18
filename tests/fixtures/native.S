.set noreorder
.text
.globl recomp_test
recomp_test:
 move $s0,$ra
 addiu $sp,$sp,-16
 li $a0,19
 jal twice
 addiu $a0,$a0,1
 sw $v0,0($sp)
 lw $t3,0($sp)
 li $t4,40
 bnel $t3,$t4,done
 li $v0,99
 beq $t3,$t4,done
 sltu $t3,$zero,$t3
 li $v0,97
done:
 move $ra,$s0
 addiu $sp,$sp,16
 jr $ra
 addiu $v0,$v0,2
twice:
 jr $ra
 addu $v0,$a0,$a0
.globl extras
extras:
 li $t7,0x3fc00000
 mtc1 $t7,$f0
 add.s $f2,$f0,$f0
 cvt.w.s $f4,$f2
 mfc1 $v1,$f4
 swl $t7,4($sp)
 swr $t7,1($sp)
 lwl $t5,4($sp)
 lwr $t5,1($sp)
 div $zero,$t5,$a1
 mflo $s2
 mfhi $s3
 .word 0xdc01001b
 .word 0xde000201
 .word 0x60048188
 jr $ra
 move $ra,$zero
.globl atomic_test
atomic_test:
 li $a0,7
 sc $a0,0($sp)
 ll $t0,0($sp)
 li $t0,42
 sc $t0,0($sp)
 ll $t1,0($sp)
 sb $zero,1($sp)
 sc $t1,0($sp)
 jr $ra
 lw $v0,0($sp)
.globl bench_test
bench_test:
 li $t0,100
 move $v0,$a1
1:
 sll $a0,$v0,5
 srl $a2,$v0,27
 or $v0,$a0,$a2
 xor $v0,$v0,$t0
 addiu $t0,$t0,-1
 bnez $t0,1b
 addiu $v0,$v0,17
 jr $ra
 nop
.globl direct_slot
 b 1f
direct_slot:
 addiu $v0,$zero,26
1:
 jr $ra
 addiu $v0,$v0,16
.globl indirect_test
indirect_test:
 move $s0,$ra
 la $t2,twice
 li $a0,21
 jalr $t2
 move $t2,$zero
 jr $s0
 move $ra,$s0
.globl integer_test
integer_test:
 li $t2,0x80000000
 div $zero,$t2,$a1
 mfhi $s0
 mflo $s1
 multu $t2,$a1
 mfhi $t5
 mflo $t6
 rotr $t7,$t5,7
 ext $v0,$t7,3,11
 ins $v0,$t6,11,7
 clz $s2,$v0
 movn $s2,$t7,$a1
 jr $ra
 sltiu $v1,$a1,-1
.globl fp_test
fp_test:
 li $t2,0x40800000
 mtc1 $t2,$f0
 sqrt.s $f2,$f0
 neg.s $f4,$f2
 c.lt.s $f4,$f2
 bc1tl 1f
 mul.s $f6,$f4,$f2
 li $v1,77
1:
 div.s $f8,$f6,$f0
 jr $ra
 mfc1 $v0,$f8

# Each vector instruction gets a fresh context. Keep the results visible
# to the differential runner even when several cases target the same lane.
.macro vector_case name, op
.globl vector_\name
vector_\name:
 .word \op
 jr $ra
 nop
.endm
vector_case identity,0xd0038088
vector_case sat0,0xd0048088
vector_case sat1,0xd0058088
vector_case sin,0xd0128088
vector_case cos,0xd0138088
vector_case exp2,0xd0148088
vector_case log2,0xd0158088
vector_case sqrt,0xd0168088
vector_case asin,0xd0170008
vector_case nsin,0xd0198088
vector_case rexp2,0xd01a8088
vector_case uc2i,0xd0380008
vector_case c2i,0xd0390008
vector_case us2i,0xd03a0088
vector_case s2i,0xd03b0088
vector_case i2us,0xd03e8088
vector_case i2s,0xd03f8088
vector_case sort2,0xd0418088
vector_case bfly1,0xd0428088
vector_case bfly2,0xd0438088
vector_case socp,0xd0450088
vector_case sum,0xd0468088
vector_case avg,0xd0478088
vector_case sort3,0xd0488088
vector_case sort4,0xd0498088
vector_case sign,0xd04a8088
vector_case constant,0xd0658088
vector_case conditional,0xd2a68088
vector_case rotate,0xf3a48088
vector_case transform,0xf1048008
vector_case scale,0xf2048088
vector_case mmove,0xf3808088
vector_case midt,0xf3838088
vector_case mzero,0xf3868088
vector_case mone,0xf3878088
vector_case quat,0xf2848088
vector_case cross,0xf2848008
vector_case cross_partial,0x66848008
vector_case det,0x67040088
vector_case compare,0x6e848008
vector_case less,0x6f848088
vector_case exponent,0x61040008
vector_case vcmp,0x6c048082
vector_case dot,0x64848088
vector_case matmul,0xf0048088
.globl vector_partial
vector_partial:
 .word 0xf7a00008
 .word 0xf7a40016
 .word 0xd7a80008
 .word 0xd7ac0016
 jr $ra
 nop
