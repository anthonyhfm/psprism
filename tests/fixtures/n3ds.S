.set noreorder
.text
.globl test_entry
test_entry:
 # The bare-metal test also enters with a nonzero argument to exercise a
 # checked fault in a linked branch's delay slot.
 beqz $a0,normal
 nop
 la $s0,faulting_store
 li $a3,73
 b fail
faulting_store:
 sw $a3,0($a0)
normal:
 move $s7,$ra
 addiu $sp,$sp,-16
 jal atomic_test
 nop
 bne $a0,$zero,fail
 li $t2,1
 bne $t0,$t2,fail
 nop
 bne $t1,$zero,fail
 nop
 bne $v0,42,fail
 nop
 li $t3,0x3f800000
 mtv $t3,S000
 vadd.s S001,S000,S000
 mfv $t4,S001
 li $t3,0x40000000
 bne $t3,$t4,fail
 nop
 # Variable shifts mask the count. SLTIU sign-extends -1 before comparing.
 li $t0,33
 li $t1,5
 sllv $t1,$t1,$t0
 bne $t1,10,fail
 sltiu $t1,$t1,-1
 beqz $t1,fail
 slti $t1,$t1,-1
 bnez $t1,fail
 nop
 # Ordered and unordered comparisons, including a likely delay slot.
 li $t0,0x3fc00000
 mtc1 $t0,$f0
 mul.s $f2,$f0,$f0
 c.lt.s $f0,$f2
 bc1f fail
 swc1 $f2,8($sp)
 lwc1 $f4,8($sp)
 trunc.w.s $f4,$f4
 mfc1 $t2,$f4
 bne $t2,2,fail
 nop
 li $t0,0x7fc00000
 mtc1 $t0,$f0
 c.le.s $f0,$f2
 bc1tl fail
 move $v0,$zero
 c.un.s $f2,$f0
 bc1f fail
 trunc.w.s $f4,$f0
 mfc1 $t2,$f4
 li $t1,0x80000000
 bne $t2,$t1,fail
 nop
 # Overlapping VFPU lanes, a swizzle and the aggregate compare flags.
 li $t1,0x3f800000
 mtv $t1,S000
 li $t1,0x40000000
 mtv $t1,S001
 .word 0xdc0000e1 # vpfxs [y,x,z,w]
 vmov.p C000,C000
 mfv $t2,S000
 bne $t2,$t1,fail
 nop
 vdot.p S010,C000,C000
 sv.s S010,0($sp)
 lw $t2,0($sp)
 li $t1,0x40a00000
 bne $t2,$t1,fail
 nop
 sv.q C000,0($sp)
 lv.q R100,0($sp)
 vcmp.p EQ,C000,R100
 bvf 5,fail
 nop
 # The output matrix aliases the right input. Multiplying by the identity
 # must preserve the unit column, even when vector rows overlap the result.
 vmidt.q M000
 vmzero.q M100
 vone.q C100
 .word 0xf0048084 # vmmul.q M100, M000, M100
 .word 0xf1848084 # vtfm4.q C100, M000, C100
 vdot.q S200,C100,C100
 mfv $t1,S200
 li $t2,0x40800000
 bne $t1,$t2,fail
 nop
 vrsq.s S200,S200
 mfv $t1,S200
 li $t2,0x3f000000
 bne $t1,$t2,fail
 nop
 # A JALR delay slot must still see the link and jump to the old target.
 la $t0,3f
 jalr $t1,$t0
 move $t0,$t1
 j fail
 nop
3:
 bne $t0,$t1,fail
 nop
 # The linked loop must yield and resume with its delay slot intact.
 li $t5,6000
 move $t7,$zero
1:
 addiu $t5,$t5,-1
 bne $t5,$zero,1b
 addiu $t7,$t7,1
 bne $t7,6000,fail
 nop
 # A cached alias must observe a write to its canonical address.
 sw $v0,4($sp)
 lui $t5,0x4000
 or $t5,$t5,$sp
 lw $t7,4($t5)
 bne $t7,$v0,fail
 nop
 # The last scratchpad word, an uncached alias and a load in a JR delay slot.
 lui $t0,1
 sw $v0,0x3ffc($t0)
 lui $t1,0x4001
 lwc1 $f2,0x3ffc($t1)
 swc1 $f2,0($t0)
 la $t2,4f
 jr $t2
 lw $t3,0($t0)
 j fail
 nop
4:
 bne $t3,$v0,fail
 nop
 ll $t4,0($t0)
 sw $zero,0($t1)
 sc $t4,0($t0)
 bnez $t4,fail
 nop
 # An indirect entry can enter inside a local-register run. Load the live
 # value from the actual incoming guest state, skipping its normal definition.
 li $t4,17
 la $t3,2f
 jr $t3
 nop
 addiu $t4,$a0,1
2:
 addu $t6,$t4,$t4
 bne $t6,34,fail
 nop
 li $t5,8
 move $t7,$zero
 j page_prev
 nop
 .balign 1024
 .space 1020
page_prev:
 addiu $t5,$t5,-1
 # The linked edge crosses a page and redispatches back to its starting PC.
 bne $t5,$zero,page_prev
 addiu $t7,$t7,1
 bne $t7,8,fail
 nop
 j page_value_prev
 nop
 .balign 1024
 .space 1020
page_value_prev:
 # The next instruction reads this temporary after a scheduler page exit.
 addiu $t4,$zero,19
 addu $t6,$t4,$t4
 bne $t6,38,fail
 nop
 move $ra,$s7
 jr $ra
 addiu $sp,$sp,16
fail:
 move $ra,$s7
 jr $ra
 li $v0,99
