! Name:         host_board.s
! Description:  The test firmware of cd_host_board (#179): an SH-1 program, assembled with sh2eb-elf-as -isa=sh,
!               that the native's CD block board runs so the Saturn side can be checked through the native's bus.
!               It answers each command the host writes in CR1-CR4 with the four words inverted and sets HIRQ bit
!               0; for a command 06xx it reads the sector at the frame address in CR2 from the drive and hands its
!               1170 words (the 2340 bytes from the header on) to the host through the data port, with HIRQ bit 2.
!               It is the test's own protocol, not the CD block's: our firmware (#180) is written from spec/cdblock.
! Version:      0.1.0
! Created:      06-12-2026
! Modified:     06-12-2026
! Author:       Sebastian Toyos
!
! The facts it rests on:
! - SH7034 on-chip registers (SH7032/SH7034 Hardware Manual REJ09B0272-0700, Tables A.1 and A.2): SCI0 from
!   05FFFEC0 (SMR0, BRR0, SCR0, TDR0, SSR0, RDR0), ITU channel 3 from 05FFFF22 (TCR3, TIOR3, TIER3, TSR3), DMAC
!   channel 0 from 05FFFF40 (SAR0, DAR0, DMAOR at +8, TCR0 at +10, CHCR0 at +14), PBDR's lower byte at 05FFFFC3.
!   SSR's and TSR's flags clear by writing 0 after reading 1 (13.2.7, 10.2.11). CHCR (9.2.4): DM 01 increments the
!   destination, RS 0011 is DREQ in single address mode from the device to memory, TS 1 moves words, DE enables;
!   DMAOR's DME enables the DMAC. SR's I is 15 after a reset: no interrupt is taken, so the program polls.
! - The board (LysergicWarp's library, third_party/cdblock, src/board/link.h and interface.h): the drive link is
!   SCI0 in clocked synchronous mode, the drive's byte strobe COMREQ on TIOCB3 (input capture B of ITU3) and its
!   link frame start COMSYNC on PB2, low on a frame's first strobe. A link frame is 13 transfers: the SH-1 sends
!   bytes 0-10, their inverted sum, then 00 when the drive's sum matched (src/drive/drive.h). The interface chip's
!   SH-1 side is at 0A000000: the data port (+0), the transfer control (+2, bit 2 set on a read while the FIFO is
!   empty), the IRQ6 flags (+4, bit 0: the host wrote CR4; a write clears the flags written 0), CR1-CR4 (+10-+16:
!   reads give the host's command, writes the response), HIRQ (+1E: a write sets the host's flags written 1). The
!   decoder hands the drive's sectors from the header on to DMA channel 0 on DREQ0, and the drive's command 06
!   reads from its frame address (bytes 1-3), a few frames before it first (src/drive/disc.h).
! - On-chip RAM at 0F000000, the sector buffer at 09000000 (the board's map, src/board/board.cpp).

	.equ	STACK, 0x0f001000	! on-chip RAM's top, the reset SP the library's own test programs use
	.equ	CMDBUF, 0x0f000100	! the link frame's 13 bytes to send

	.equ	HIRQ_ANSWER, 0x0001	! this program's host flags: a command answered,
	.equ	HIRQ_SECTOR, 0x0004	! and a sector's words on their way through the data port
	.equ	CMD_READ, 6		! CR1's upper byte that asks for a sector
	.equ	DRIVE_PLAY, 0x06	! the drive's command that reads on from a frame address
	.equ	DRIVE_SPEED, 2		! byte 10: double speed
	.equ	LINK_BYTES, 13
	.equ	SECTOR_WORDS, 1170	! 2340 bytes from the header on: 2352 less the 12 of the sync
	.equ	FIFO_WORDS, 6		! the interface chip's FIFO (Interface::fifo_words); 1170 = 6 x 195
	.equ	CHCR_READ, 0x4309	! DM 01, RS 0011, TS 1, DE 1
	.equ	SMR_CLOCKED, 0x80	! C/A: clocked synchronous, CKS 0
	.equ	SCR_TE_RE, 0x30
	.equ	TIOR_IOB_FALLING, 0x50	! IOB 101: input capture of TIOCB3's falling edge
	.equ	SSR_TDRE, 0x80
	.equ	SSR_RDRF, 0x40
	.equ	TSR_IMFB, 0x02
	.equ	CHCR_TE, 0x02
	.equ	PB2, 0x04
	.equ	FIFO_EMPTY, 0x04
	.equ	IRQ6_CR4, 0x01

	.text
	.org	0
	.long	start			! vector 0: power-on reset PC
	.long	STACK			! vector 1: power-on reset SP
	.long	start			! vector 2: manual reset PC
	.long	STACK			! vector 3: manual reset SP
	.long	fault			! vectors 4 to 10: illegal instructions and address errors stop here
	.long	fault
	.long	fault
	.long	fault
	.long	fault
	.long	fault
	.long	fault

	.org	0x400
start:
	mov.l	iface_ptr, r8
	mov.l	sci0_ptr, r9
	mov.l	itu3_ptr, r10
	mov.l	dmac0_ptr, r11
	mov.l	pbdr_ptr, r12
	mov.l	buffer_ptr, r13
	! SCI0: clocked synchronous on the internal clock, BRR 0 (32 cycles a byte at CKS 0), sending and receiving
	mov	#SMR_CLOCKED, r0
	mov.b	r0, @(0, r9)
	mov	#0, r0
	mov.b	r0, @(1, r9)
	mov	#SCR_TE_RE, r0
	mov.b	r0, @(2, r9)
	! ITU3: COMREQ's strobes set IMFB
	mov	#TIOR_IOB_FALLING, r0
	mov.b	r0, @(1, r10)

! Waits for the host's command, answers it.
idle:
	mov.w	@(4, r8), r0
	tst	#IRQ6_CR4, r0
	bt	idle
	mov	#-2, r0			! clear the CR4 flag, keep the others
	mov.w	r0, @(4, r8)
	mov.w	@(0x10, r8), r0
	mov	r0, r1
	mov.w	@(0x12, r8), r0
	mov	r0, r2
	mov.w	@(0x14, r8), r0
	mov	r0, r3
	mov.w	@(0x16, r8), r0
	mov	r0, r4
	not	r1, r0
	mov.w	r0, @(0x10, r8)
	not	r2, r0
	mov.w	r0, @(0x12, r8)
	not	r3, r0
	mov.w	r0, @(0x14, r8)
	not	r4, r0
	mov.w	r0, @(0x16, r8)
	mov	#HIRQ_ANSWER, r0
	mov.w	r0, @(0x1e, r8)
	extu.w	r1, r0
	shlr8	r0
	cmp/eq	#CMD_READ, r0
	bf	idle
	! the header the sector must carry: CR3 (minute, second) and CR4 (frame, mode)
	extu.w	r3, r5
	shll16	r5
	extu.w	r4, r0
	or	r0, r5

	bsr	arm
	nop
	! the drive's command: 06, the frame address in bytes 1-3 (CR2's 16 bits), the speed in byte 10
	mov.l	cmdbuf_ptr, r7
	mov	#0, r0
	mov	#LINK_BYTES, r1
	mov	r7, r3
zero:
	mov.b	r0, @r3
	add	#-1, r1
	add	#1, r3
	tst	r1, r1
	bf	zero			! BF/S is the SH-2's
	mov	#DRIVE_PLAY, r0
	mov.b	r0, @r7
	mov	r2, r0
	mov.b	r0, @(3, r7)		! the frame address's low byte
	shlr8	r0
	mov.b	r0, @(2, r7)
	mov	#DRIVE_SPEED, r0
	mov.b	r0, @(10, r7)
	extu.b	r2, r0			! the sum of bytes 0-10: 06 + the address's two bytes + the speed
	mov	r2, r1
	shlr8	r1
	extu.b	r1, r1
	add	r1, r0
	add	#DRIVE_PLAY, r0
	add	#DRIVE_SPEED, r0
	not	r0, r0
	mov.b	r0, @(11, r7)		! byte 12 stays 00

	! the link frame: its first strobe has COMSYNC low
sync:
	bsr	strobe
	nop
	mov.b	@r12, r0
	tst	#PB2, r0
	bf	sync
	mov	#0, r6
send:
	mov	r6, r0
	mov.b	@(r0, r7), r0
	mov.b	r0, @(3, r9)		! TDR0
	mov.b	@(4, r9), r0
	and	#~SSR_TDRE & 0xff, r0
	mov.b	r0, @(4, r9)		! TDRE cleared: the transfer starts
receive:
	mov.b	@(4, r9), r0
	tst	#SSR_RDRF, r0
	bt	receive
	and	#~SSR_RDRF & 0xff, r0
	mov.b	r0, @(4, r9)		! the drive's byte taken
	add	#1, r6
	mov	r6, r0
	cmp/eq	#LINK_BYTES, r0
	bt	wait_sector
	bsr	strobe
	nop
	bra	send
	nop

! The first sector with the header asked for. The ones the drive reads before it are read again over.
wait_sector:
	mov.w	@(14, r11), r0
	tst	#CHCR_TE, r0
	bt	wait_sector
	mov.l	@r13, r0
	cmp/eq	r5, r0
	bt	deliver
	bsr	arm
	nop
	bra	wait_sector
	nop

! Its words to the host, FIFO_WORDS at a time, each batch once the FIFO is empty.
deliver:
	mov	#HIRQ_SECTOR, r0
	mov.w	r0, @(0x1e, r8)
	mov	r13, r1
	mov.w	sector_words, r2
batch:
	mov.w	@(2, r8), r0
	tst	#FIFO_EMPTY, r0
	bt	batch
	mov	#FIFO_WORDS, r3
put:
	mov.w	@r1+, r0
	mov.w	r0, @r8
	add	#-1, r2
	add	#-1, r3
	tst	r3, r3
	bf	put
	tst	r2, r2
	bf	batch
	bra	idle
	nop

! Waits for COMREQ's strobe and clears IMFB.
strobe:
	mov.b	@(3, r10), r0
	tst	#TSR_IMFB, r0
	bt	strobe
	and	#~TSR_IMFB & 0xff, r0
	rts
	mov.b	r0, @(3, r10)

! DMA channel 0 armed for one sector into the buffer.
arm:
	mov.w	@(14, r11), r0		! TE read as 1 clears with the write of 0
	mov	#0, r0
	mov.w	r0, @(14, r11)
	mov.l	r13, @(4, r11)		! DAR0
	mov.w	sector_words, r0
	mov.w	r0, @(10, r11)		! TCR0
	mov.w	chcr_read, r0
	mov.w	r0, @(14, r11)		! CHCR0
	mov	#1, r0
	rts
	mov.w	r0, @(8, r11)		! DMAOR: DME

fault:
	bra	fault
	nop

	.align	2
sector_words:	.word	SECTOR_WORDS
chcr_read:	.word	CHCR_READ
	.align	4
iface_ptr:	.long	0x0a000000
sci0_ptr:	.long	0x05fffec0
itu3_ptr:	.long	0x05ffff22
dmac0_ptr:	.long	0x05ffff40
pbdr_ptr:	.long	0x05ffffc3
buffer_ptr:	.long	0x09000000
cmdbuf_ptr:	.long	CMDBUF
