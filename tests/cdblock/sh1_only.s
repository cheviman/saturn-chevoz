! Name:         sh1_only.s
! Description:  The SH-1-only check (#178): an SH-1 program, assembled with sh2eb-elf-as -isa=sh (which refuses
!               every SH-2-only mnemonic), that runs on LysergicWarp's CD block board and executes the encodings
!               of two SH-2-only instructions, MUL.L and DT, and one in a delay slot. On the SH-1 each one is an
!               illegal instruction: the board must take the exception, not run them.
! Version:      0.1.0
! Created:      05-12-2026
! Modified:     05-12-2026
! Author:       Sebastian Toyos
!
! The facts:
! - MUL.L Rm,Rn is 0000nnnnmmmm0111 and DT Rn is 0100nnnn00010000, both SH-2 only (SH-1/SH-2/SH-DSP Software
!   Manual REJ09B0171-0500O, 6.1.39 p. 216 and 6.1.22 p. 170): an SH-1 decodes them as undefined code.
! - Undefined code outside a delay slot is a general illegal instruction, vector 4, and the PC saved is
!   the beginning of the undefined code; in a delay slot it is a slot illegal instruction, vector 6, and the PC saved is
!   the branch destination of the delayed branch before it (SH7032/SH7034 Hardware Manual REJ09B0272-0700, 4.5.3
!   and 4.5.4, p. 62; vectors in Table 4.2, p. 54).
! - Exception entry pushes SR, then PC: on entry @r15 is the PC, @(4,r15) the SR (same sections).

! What the test reads, in on-chip RAM at RESULTS (the test, emu/tests/cdblock/sh1_only.cpp, names the same words):
!   +0  general illegal instructions taken      +4  the PC each one saved (two words, +4 and +8)
!   +12 MACL after MULU (the control)           +16 DONE once the program reached its end
!   +20 MACL at the end                         +24 r1 at the end       +28 T at the end
!   +32 slot illegal instructions taken         +36 the PC the slot one saved

	.equ	RESULTS, 0x0f000000	! the SH7034's on-chip RAM, which the library's board maps there
	.equ	STACK, 0x0f001000	! its top: the reset SP the library's own test programs use
	.equ	DONE, 0x600d
	.equ	MULL_AT, 0x480		! where the MUL.L word sits; the test checks the saved PCs against these
	.equ	DT_AT, 0x482
	.equ	SLOT_AT, 0x4a0		! the BRA whose delay slot holds a DT word; it jumps to SLOT_AT + 4

	.text
	.org	0
	.long	start			! vector 0: power-on reset PC
	.long	STACK			! vector 1: power-on reset SP
	.long	start			! vector 2: manual reset PC
	.long	STACK			! vector 3: manual reset SP
	.long	illegal			! vector 4: general illegal instruction
	.long	unexpected		! vector 5: reserved
	.long	slot_illegal		! vector 6: slot illegal instruction
	.long	unexpected		! vectors 7 and 8: reserved
	.long	unexpected
	.long	unexpected		! vector 9: CPU address error
	.long	unexpected		! vector 10: DMA address error

	.org	0x400
start:
	mov.l	results_ptr, r8
	mov	#0, r0
	mov.l	r0, @r8			! no exception taken yet
	mov.l	r0, @(32, r8)
	mov	#3, r1
	mov	#5, r2
	mulu	r1, r2			! the control: an SH-1 multiply (16 x 16), MACL = 15, no exception
	sts	macl, r0
	mov.l	r0, @(12, r8)
	mov	#1, r1			! if DT ran, r1 would become 0 and T 1
	clrt				! and if MUL.L ran, MACL would become 1 x 5 = 5
	bra	sh2_words
	nop

	.org	MULL_AT
sh2_words:
	.word	0x0127			! MUL.L r2,r1: 0000 0001 0010 0111
	.word	0x4110			! DT r1:       0100 0001 0001 0000
	sts	macl, r0
	mov.l	r0, @(20, r8)
	mov.l	r1, @(24, r8)
	movt	r0
	mov.l	r0, @(28, r8)
	bra	slot_case
	nop

	.org	SLOT_AT
slot_case:
	bra	after_slot
	.word	0x4110			! DT r1 in the delay slot: a slot illegal instruction
after_slot:
	mov.w	done_word, r0
	mov.l	r0, @(16, r8)
end:
	bra	end
	nop

! General illegal instruction: count it, keep the PC it saved, and go on at the next instruction.
illegal:
	mov.l	r0, @-r15
	mov.l	r3, @-r15
	mov.l	@r8, r0
	add	#1, r0
	mov.l	r0, @r8
	shll2	r0
	mov.l	@(8, r15), r3		! the saved PC, under the two words pushed here
	mov.l	r3, @(r0, r8)		! the n-th one at RESULTS + 4n
	add	#2, r3
	mov.l	r3, @(8, r15)
	mov.l	@r15+, r3
	mov.l	@r15+, r0
	rte
	nop

! Slot illegal instruction: the saved PC is the branch's jump address, where the program goes on.
slot_illegal:
	mov.l	r0, @-r15
	mov.l	@(32, r8), r0
	add	#1, r0
	mov.l	r0, @(32, r8)
	mov.l	@(4, r15), r0
	mov.l	r0, @(36, r8)
	mov.l	@r15+, r0
	rte
	nop

! Any other exception: stop where the test sees no DONE.
unexpected:
	bra	unexpected
	nop

	.align	2
results_ptr:
	.long	RESULTS
done_word:
	.word	DONE
