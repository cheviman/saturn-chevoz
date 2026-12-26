/* Name:        bootrom.ld
 * Description: chevoz's boot ROM in the SH-2's address space: the reset vectors at 0, and reboot_entry at 420H,
 *              where libjanus's bios_execute() jumps (sdk/janus/libjanus/bios.h) (#335)
 * Version:     0.1.0
 * Created:     26-12-2026
 * Modified:    26-12-2026
 * Author:      Sebastian Toyos
 */
OUTPUT_FORMAT("elf32-sh")
ENTRY(reset)

SECTIONS
{
	. = 0;
	.text :
	{
		KEEP(*(.vectors))
		. = 0x420;
		KEEP(*(.reboot))
		*(.text .text.*)
		*(.rodata .rodata.*)
	}
	/* Nothing is kept in variables: everything the ROM remembers is at a fixed place in work RAM. */
	.data : { *(.data .data.* .bss .bss.* COMMON) }
	ASSERT(SIZEOF(.data) == 0, "the boot ROM has no variables")
	ASSERT(SIZEOF(.text) <= 0x80000, "the ROM is 512 KB")
	/DISCARD/ : { *(.comment) *(.eh_frame) }
}
