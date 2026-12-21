/**
 *    Name:         dsp_dis.c
 *    Description:  The SCU DSP's disassembler (#49): see dsp_dis.h. The fields are dsp_isa.h's, from the SCU User's
 *                  Manual's chapter 4.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 *
 *    Every command is decoded into its fields, written, and built again from those fields alone: when what comes
 *    back is not the word, the word had a bit set outside its command's fields, and it is written as DW. So the
 *    text always assembles into the word, and a program with a stray bit doesn't read as a clean one.
 */

#include <stdio.h>
#include <string.h>
#include "dsp_dis.h"
#include "dsp_isa.h"

// What separates the parts of an operation command on its line.
#define PART_SEPARATOR "  "
// A code with no name in its table.
#define NO_NAME NULL

// The ALU's mnemonics by code (dsp_isa.h's DSP_ALU_*): 7 and 12 to 14 are no operation of the manual's.
static const char * const ALU_NAMES[DSP_ALU_MASK + 1] = {
	"NOP", "AND", "OR", "XOR", "ADD", "SUB", "AD2", NO_NAME,
	"SR", "RR", "SL", "RL", NO_NAME, NO_NAME, NO_NAME, "RL8"
};

// The X- and Y-bus sources by code.
static const char * const BUS_SOURCE_NAMES[DSP_BUS_SOURCE_MASK + 1] = {
	"M0", "M1", "M2", "M3", "MC0", "MC1", "MC2", "MC3"
};

// MOV [s],[d]'s sources by code: 8 and 11 to 15 are none.
static const char * const D1_SOURCE_NAMES[DSP_D1_SOURCE_MASK + 1] = {
	"M0", "M1", "M2", "M3", "MC0", "MC1", "MC2", "MC3",
	NO_NAME, "ALL", "ALH", NO_NAME, NO_NAME, NO_NAME, NO_NAME, NO_NAME
};

// The D1 bus's destinations by code: 8 and 9 are unused.
static const char * const D1_DEST_NAMES[DSP_D1_DEST_MASK + 1] = {
	"MC0", "MC1", "MC2", "MC3", "RX", "PL", "RA0", "WA0",
	NO_NAME, NO_NAME, "LOP", "TOP", "CT0", "CT1", "CT2", "CT3"
};

// The load immediate's destinations by code: 8, 9, 11 and 13 to 15 are unused.
static const char * const MVI_DEST_NAMES[DSP_MVI_DEST_MASK + 1] = {
	"MC0", "MC1", "MC2", "MC3", "RX", "PL", "RA0", "WA0",
	NO_NAME, NO_NAME, "LOP", NO_NAME, "PC", NO_NAME, NO_NAME, NO_NAME
};

// The data RAM banks a DMA names.
static const char * const DMA_RAM_NAMES[DSP_DMA_RAM_MASK + 1] = { "M0", "M1", "M2", "M3" };

static const int DMA_ADD_NUMBERS[DSP_DMA_ADD_MODES] = DSP_DMA_ADD_NUMBERS;

// A status's name ("Z", "NZS"...), or NO_NAME for a status the manual doesn't have.
static const char *
status_name(uint32_t status)
{
	const int is_true = (status & DSP_STATUS_TRUE) != 0;

	switch (status & ~(uint32_t)DSP_STATUS_TRUE) {
	case DSP_STATUS_Z:
		return is_true ? "Z" : "NZ";
	case DSP_STATUS_S:
		return is_true ? "S" : "NS";
	case DSP_STATUS_ZS:
		return is_true ? "ZS" : "NZS";
	case DSP_STATUS_C:
		return is_true ? "C" : "NC";
	case DSP_STATUS_T0:
		return is_true ? "T0" : "NT0";
	default:
		return NO_NAME;
	}
}

// A field of bits sign extended to 32.
static int32_t
sign_extend(uint32_t value, int bits)
{
	const uint32_t sign = 1UL << (bits - 1);

	return (int32_t)((value ^ sign) - sign);
}

// Adds a part to an operation command's text.
static void
part_add(char *text, size_t size, const char *part)
{
	if (text[0] != '\0') {
		strncat(text, PART_SEPARATOR, size - strlen(text) - 1);
	}
	strncat(text, part, size - strlen(text) - 1);
}

// An operation command: its text, and in *canonical the word its fields alone give. Returns 0 when a field holds
// a code of no command.
static int
operation(uint32_t word, char *text, size_t size, uint32_t *canonical)
{
	char part[DSP_DISASSEMBLY_MAX];
	uint32_t built = 0;

	text[0] = '\0';

	const uint32_t alu = (word >> DSP_ALU_SHIFT) & DSP_ALU_MASK;
	if (ALU_NAMES[alu] == NO_NAME) {
		return 0;
	}
	if (alu != DSP_ALU_NOP) {
		part_add(text, size, ALU_NAMES[alu]);
	}
	built |= alu << DSP_ALU_SHIFT;

	// The X bus: one source field for MOV [s],X and MOV [s],P.
	const uint32_t x_source = (word >> DSP_X_SOURCE_SHIFT) & DSP_BUS_SOURCE_MASK;
	const uint32_t x_p = (word >> DSP_X_P_SHIFT) & DSP_X_P_MASK;
	if (word & DSP_X_TO_RX) {
		snprintf(part, sizeof(part), "MOV %s,X", BUS_SOURCE_NAMES[x_source]);
		part_add(text, size, part);
		built |= DSP_X_TO_RX | (x_source << DSP_X_SOURCE_SHIFT);
	}
	// Bit 24 moves something into P and bit 23 says what (dsp_isa.h): bit 23 alone moves nothing, and is left out
	// of what the fields build, so the word shows as a command with a stray bit. The BIOS's program has one.
	if (x_p == DSP_X_P_MUL) {
		part_add(text, size, "MOV MUL,P");
		built |= x_p << DSP_X_P_SHIFT;
	} else if (x_p == DSP_X_P_RAM) {
		snprintf(part, sizeof(part), "MOV %s,P", BUS_SOURCE_NAMES[x_source]);
		part_add(text, size, part);
		built |= (x_p << DSP_X_P_SHIFT) | (x_source << DSP_X_SOURCE_SHIFT);
	}

	// The Y bus, the same way.
	const uint32_t y_source = (word >> DSP_Y_SOURCE_SHIFT) & DSP_BUS_SOURCE_MASK;
	const uint32_t y_a = (word >> DSP_Y_A_SHIFT) & DSP_Y_A_MASK;
	if (word & DSP_Y_TO_RY) {
		snprintf(part, sizeof(part), "MOV %s,Y", BUS_SOURCE_NAMES[y_source]);
		part_add(text, size, part);
		built |= DSP_Y_TO_RY | (y_source << DSP_Y_SOURCE_SHIFT);
	}
	if (y_a == DSP_Y_A_CLEAR) {
		part_add(text, size, "CLR A");
	} else if (y_a == DSP_Y_A_ALU) {
		part_add(text, size, "MOV ALU,A");
	} else if (y_a == DSP_Y_A_RAM) {
		snprintf(part, sizeof(part), "MOV %s,A", BUS_SOURCE_NAMES[y_source]);
		part_add(text, size, part);
		built |= y_source << DSP_Y_SOURCE_SHIFT;
	}
	built |= y_a << DSP_Y_A_SHIFT;

	// The D1 bus.
	const uint32_t d1 = (word >> DSP_D1_SHIFT) & DSP_D1_MASK;
	const uint32_t dest = (word >> DSP_D1_DEST_SHIFT) & DSP_D1_DEST_MASK;
	if (d1 == DSP_D1_IMMEDIATE) {
		if (D1_DEST_NAMES[dest] == NO_NAME) {
			return 0;
		}
		const uint32_t immediate = word & DSP_D1_IMMEDIATE_MASK;
		snprintf(part, sizeof(part), "MOV %ld,%s", (long)sign_extend(immediate, 8), D1_DEST_NAMES[dest]);
		part_add(text, size, part);
		built |= (d1 << DSP_D1_SHIFT) | (dest << DSP_D1_DEST_SHIFT) | immediate;
	} else if (d1 == DSP_D1_SOURCE) {
		const uint32_t source = word & DSP_D1_SOURCE_MASK;
		if (D1_DEST_NAMES[dest] == NO_NAME || D1_SOURCE_NAMES[source] == NO_NAME) {
			return 0;
		}
		snprintf(part, sizeof(part), "MOV %s,%s", D1_SOURCE_NAMES[source], D1_DEST_NAMES[dest]);
		part_add(text, size, part);
		built |= (d1 << DSP_D1_SHIFT) | (dest << DSP_D1_DEST_SHIFT) | source;
	} else if (d1 != DSP_D1_NONE) {
		return 0;
	}

	if (text[0] == '\0') {
		part_add(text, size, ALU_NAMES[DSP_ALU_NOP]);
	}
	*canonical = built;
	return 1;
}

// A load immediate. RA0, WA0, LOP and PC hold addresses and counts, written unsigned in hexadecimal; the others
// hold values, written signed.
static int
load_immediate(uint32_t word, char *text, size_t size, uint32_t *canonical)
{
	const uint32_t dest = (word >> DSP_MVI_DEST_SHIFT) & DSP_MVI_DEST_MASK;
	if (MVI_DEST_NAMES[dest] == NO_NAME) {
		return 0;
	}
	const int is_unsigned = (dest == DSP_DEST_RA0 || dest == DSP_DEST_WA0 || dest == DSP_DEST_LOP || dest == DSP_DEST_PC);
	const int conditional = (word & DSP_MVI_CONDITIONAL) != 0;
	const int bits = conditional ? DSP_MVI_CONDITIONAL_BITS : DSP_MVI_IMMEDIATE_BITS;
	const uint32_t immediate = word & ((1UL << bits) - 1);
	char number[32];

	if (is_unsigned) {
		snprintf(number, sizeof(number), "0x%lX", (unsigned long)immediate);
	} else {
		snprintf(number, sizeof(number), "%ld", (long)sign_extend(immediate, bits));
	}

	uint32_t built = (DSP_CLASS_MVI << DSP_CLASS_SHIFT) | (dest << DSP_MVI_DEST_SHIFT) | immediate;
	if (conditional) {
		const uint32_t status = (word >> DSP_MVI_STATUS_SHIFT) & DSP_MVI_STATUS_MASK;
		if (status_name(status) == NO_NAME) {
			return 0;
		}
		snprintf(text, size, "MVI %s,%s,%s", number, MVI_DEST_NAMES[dest], status_name(status));
		built |= DSP_MVI_CONDITIONAL | (status << DSP_MVI_STATUS_SHIFT);
	} else {
		snprintf(text, size, "MVI %s,%s", number, MVI_DEST_NAMES[dest]);
	}
	*canonical = built;
	return 1;
}

// A DMA: "DMA", an H with hold, the add number unless it is the default's, then the two ends and the count.
static int
dma(uint32_t word, char *text, size_t size, uint32_t *canonical)
{
	const uint32_t mode = (word >> DSP_DMA_ADD_SHIFT) & DSP_DMA_ADD_MASK;
	const uint32_t bank = (word >> DSP_DMA_RAM_SHIFT) & DSP_DMA_RAM_MASK;
	const int to_d0 = (word & DSP_DMA_TO_D0) != 0;
	const int program_ram = (word & DSP_DMA_PROGRAM_RAM) != 0;
	char mnemonic[16];
	char count[16];
	uint32_t built = (DSP_KIND_DMA << DSP_KIND_SHIFT) | (mode << DSP_DMA_ADD_SHIFT) | (bank << DSP_DMA_RAM_SHIFT)
		| (word & (DSP_DMA_HOLD | DSP_DMA_COUNT_RAM | DSP_DMA_TO_D0 | DSP_DMA_PROGRAM_RAM));

	// Program RAM is a destination only (p. 135), and then no data RAM bank is named.
	if (program_ram && (to_d0 || bank != 0)) {
		return 0;
	}

	if (DMA_ADD_NUMBERS[mode] == DSP_DMA_ADD_DEFAULT) {
		snprintf(mnemonic, sizeof(mnemonic), "DMA%s", (word & DSP_DMA_HOLD) ? "H" : "");
	} else {
		snprintf(mnemonic, sizeof(mnemonic), "DMA%s%d", (word & DSP_DMA_HOLD) ? "H" : "", DMA_ADD_NUMBERS[mode]);
	}

	if (word & DSP_DMA_COUNT_RAM) {
		const uint32_t source = word & DSP_DMA_COUNT_SOURCE_MASK;
		snprintf(count, sizeof(count), "%s", BUS_SOURCE_NAMES[source]);
		built |= source;
	} else {
		const uint32_t immediate = word & DSP_DMA_COUNT_MASK;
		snprintf(count, sizeof(count), "%lu", (unsigned long)immediate);
		built |= immediate;
	}

	const char * const ram = program_ram ? "PRG" : DMA_RAM_NAMES[bank];
	if (to_d0) {
		snprintf(text, size, "%s %s,D0,%s", mnemonic, ram, count);
	} else {
		snprintf(text, size, "%s D0,%s,%s", mnemonic, ram, count);
	}
	*canonical = built;
	return 1;
}

static int
jump(uint32_t word, char *text, size_t size, uint32_t *canonical)
{
	const uint32_t address = word & DSP_JMP_ADDRESS_MASK;
	uint32_t built = (DSP_KIND_JMP << DSP_KIND_SHIFT) | address;

	if (word & DSP_JMP_CONDITIONAL) {
		const uint32_t status = (word >> DSP_JMP_STATUS_SHIFT) & DSP_JMP_STATUS_MASK;
		if (status_name(status) == NO_NAME) {
			return 0;
		}
		snprintf(text, size, "JMP %s,%lu", status_name(status), (unsigned long)address);
		built |= DSP_JMP_CONDITIONAL | (status << DSP_JMP_STATUS_SHIFT);
	} else {
		snprintf(text, size, "JMP %lu", (unsigned long)address);
	}
	*canonical = built;
	return 1;
}

const char *
dsp_disassemble(uint32_t word, char *text, size_t size)
{
	// What the fields alone build, when the word is a command: equal to the word unless it has a stray bit.
	uint32_t canonical = word;
	int known = 0;

	if (size == 0) {
		return text;
	}
	text[0] = '\0';

	switch (word >> DSP_CLASS_SHIFT) {
	case DSP_CLASS_OPERATION:
		known = operation(word, text, size, &canonical);
		break;
	case DSP_CLASS_MVI:
		known = load_immediate(word, text, size, &canonical);
		break;
	case DSP_CLASS_OTHER:
		switch (word >> DSP_KIND_SHIFT) {
		case DSP_KIND_DMA:
			known = dma(word, text, size, &canonical);
			break;
		case DSP_KIND_JMP:
			known = jump(word, text, size, &canonical);
			break;
		case DSP_KIND_LOOP:
			known = 1;
			canonical = (word & DSP_LOOP_LPS) ? DSP_WORD_LPS : DSP_WORD_BTM;
			snprintf(text, size, "%s", (word & DSP_LOOP_LPS) ? "LPS" : "BTM");
			break;
		default:
			known = 1;
			canonical = (word & DSP_END_INTERRUPT) ? DSP_WORD_ENDI : DSP_WORD_END;
			snprintf(text, size, "%s", (word & DSP_END_INTERRUPT) ? "ENDI" : "END");
			break;
		}
		break;
	default:
		break;
	}

	if (!known) {
		snprintf(text, size, "DW 0x%08lX", (unsigned long)word);
	} else if (canonical != word) {
		char command[DSP_DISASSEMBLY_MAX];

		snprintf(command, sizeof(command), "%s", text);
		snprintf(text, size, "DW 0x%08lX ; %s, and 0x%08lX", (unsigned long)word, command,
			(unsigned long)(word ^ canonical));
	}
	return text;
}
