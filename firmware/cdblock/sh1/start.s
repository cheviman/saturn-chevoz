! Name:         start.s
! Description:  The SH-1's vectors and startup for our CD block firmware (#180): the stack, .data and .bss, then
!               cdfw_main. SR's mask is 15 until hal_irq_start opens it. An illegal instruction
!               or an address error restarts it (spec/cdblock/board.md section 8, "A software restart").
! Version:      0.1.0
! Created:      26-12-2026
! Modified:     26-12-2026
! Author:       Sebastian Toyos

	.section .vectors, "a"
	.long	start			! 0: power-on reset PC
	.long	stack_top		! 1: power-on reset SP
	.long	start			! 2: manual reset PC
	.long	stack_top		! 3: manual reset SP
	.rept	68			! 4-71: exceptions, traps and interrupts not used
	.long	fault
	.endr
	.long	_cdfw_vector_dma0	! 72: DEI0
	.long	fault			! 73
	.long	_cdfw_vector_dma1	! 74: DEI1
	.rept	18			! 75-92
	.long	fault
	.endr
	.long	_cdfw_vector_strobe	! 93: IMIB3
	.rept	6			! 94-99
	.long	fault
	.endr
	.long	_cdfw_vector_serial	! 100: ERI0
	.long	_cdfw_vector_serial	! 101: RXI0
	.rept	26			! 102-127
	.long	fault
	.endr

	.section .text.start, "ax"
	.global	start
start:
	mov	#15, r0			! a restart from a fault finds the mask open
	shll2	r0
	shll2	r0
	ldc	r0, sr
	mov.l	stack_ptr, r15
	mov.l	data_load, r0
	mov.l	data_start, r1
	mov.l	data_end, r2
	bra	copy_test
	nop
copy:
	mov.b	@r0+, r3
	mov.b	r3, @r1
	add	#1, r1
copy_test:
	cmp/hs	r2, r1
	bf	copy
	mov.l	bss_start, r1
	mov.l	bss_end, r2
	mov	#0, r3
	bra	zero_test
	nop
zero:
	mov.b	r3, @r1
	add	#1, r1
zero_test:
	cmp/hs	r2, r1
	bf	zero
	mov.l	main_ptr, r0
	jmp	@r0
	nop

fault:
	bra	start
	nop

	.align	2
stack_ptr:	.long	stack_top
data_load:	.long	data_load_at
data_start:	.long	data_begin
data_end:	.long	data_finish
bss_start:	.long	bss_begin
bss_end:	.long	bss_finish
main_ptr:	.long	_cdfw_main
