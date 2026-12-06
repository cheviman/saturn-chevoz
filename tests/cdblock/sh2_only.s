! Name:         sh2_only.s
! Description:  Two SH-2-only instructions for cdblock_sh1_isa (#464): the assembler must refuse each under
!               -isa=sh (the SH-1) and take both under -isa=sh2, the control. sh1_isa.cmake assembles each line
!               alone, so one refused line can't hide the other.
! Version:      0.1.0
! Created:      05-12-2026
! Modified:     05-12-2026
! Author:       Sebastian Toyos

	mul.l	r2, r1
	dt	r1
