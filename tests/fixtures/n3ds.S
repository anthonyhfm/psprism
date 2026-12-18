.set noreorder
.text
.globl test_entry
test_entry:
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
 # The linked loop must yield and resume with its delay slot intact.
 li $t5,6000
 move $t7,$zero
1:
 addiu $t5,$t5,-1
 bne $t5,$zero,1b
 addiu $t7,$t7,1
 bne $t7,6000,fail
 nop
 # Cached aliases must take the same checked RAM fast path.
 sw $v0,4($sp)
 lui $t5,0x4000
 or $t5,$t5,$sp
 lw $t7,4($t5)
 bne $t7,$v0,fail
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
