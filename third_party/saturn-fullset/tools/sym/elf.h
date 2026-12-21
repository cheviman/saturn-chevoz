/**
 *    Name:         elf.h
 *    Description:  A reader for the 32-bit big-endian ELF files the SH-2 toolchain writes: the sections
 *                  and the symbols, from the whole file in memory.
 *    Version:      0.1.0
 *    Created:      18-11-2026
 *    Modified:     18-11-2026
 *    Author:       Sebastian Toyos
 */

#ifndef SATSYM_ELF_H
#define SATSYM_ELF_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define ELF_SHT_SYMTAB		2u
#define ELF_SHT_NOBITS		8u
#define ELF_SHF_ALLOC		0x2u
#define ELF_SHF_EXECINSTR	0x4u
#define ELF_SHN_UNDEF		0u
#define ELF_STT_NOTYPE		0u
#define ELF_STT_FUNC		2u
#define ELF_STB_LOCAL		0u
#define ELF_STB_GLOBAL		1u
#define ELF_STB_WEAK		2u

typedef struct elf_section {
	const char *name;		// from .shstrtab; "" when the section has no name
	uint32_t type;
	uint32_t flags;
	uint32_t addr;
	uint32_t offset;
	uint32_t size;
	uint32_t link;
	uint32_t info;
	uint32_t entsize;
	const uint8_t *data;	// the section's bytes in the file; NULL for SHT_NOBITS or size 0
} elf_section_t;

typedef struct elf_symbol {
	const char *name;		// from the symbol table's string table; "" when it has none
	uint32_t value;
	uint32_t size;
	uint8_t type;			// st_info & 0xF
	uint8_t bind;			// st_info >> 4
	uint16_t shndx;
} elf_symbol_t;

typedef struct elf {
	uint8_t *file;
	size_t file_size;
	elf_section_t *sections;	// every section header, index 0 included
	uint32_t section_count;
	elf_symbol_t *symbols;		// every entry of the SHT_SYMTAB section, index 0 included; NULL without one
	uint32_t symbol_count;
} elf_t;

// Loads the whole file and checks it: the ELF magic, ELFCLASS32, ELFDATA2MSB, that every section's
// bytes and every name lie inside the file. On failure it returns false with a message in error and
// leaves elf empty; elf_free is safe on it either way.
bool elf_load(elf_t *elf, const char *path, char *error, size_t error_size);
void elf_free(elf_t *elf);

// The first section with that name, or NULL.
const elf_section_t *elf_section_find(const elf_t *elf, const char *name);

uint16_t elf_be16(const uint8_t *p);
uint32_t elf_be32(const uint8_t *p);

#endif
