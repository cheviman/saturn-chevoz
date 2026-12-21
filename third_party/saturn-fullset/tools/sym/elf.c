/**
 *    Name:         elf.c
 *    Description:  The reader for the 32-bit big-endian ELF files the SH-2 toolchain writes.
 *    Version:      0.1.0
 *    Created:      18-11-2026
 *    Modified:     18-11-2026
 *    Author:       Sebastian Toyos
 */

#include "elf.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

uint16_t elf_be16(const uint8_t *p)
{
	// The SH-2 is big-endian, so the first byte is the high byte.
	return (uint16_t)(((uint16_t)p[0] << 8) | (uint16_t)p[1]);
}

uint32_t elf_be32(const uint8_t *p)
{
	return (uint32_t)(((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) |
	                  ((uint32_t)p[2] << 8) | (uint32_t)p[3]);
}

// Fails the load: writes the reason, frees everything, zeroes the struct.
static void elf_load_fail(elf_t *elf, char *error, size_t error_size, const char *reason)
{
	if (error && error_size > 0)
		snprintf(error, error_size, "%s", reason);

	free(elf->symbols);
	free(elf->sections);
	free(elf->file);
	memset(elf, 0, sizeof(*elf));
}

bool elf_load(elf_t *elf, const char *path, char *error, size_t error_size)
{
	memset(elf, 0, sizeof(*elf));

	FILE *fp = fopen(path, "rb");
	if (!fp) {
		elf_load_fail(elf, error, error_size, "cannot open file");
		return false;
	}

	// Get the file size.
	if (fseek(fp, 0, SEEK_END) != 0) {
		fclose(fp);
		elf_load_fail(elf, error, error_size, "cannot seek file");
		return false;
	}
	long fsize = ftell(fp);
	if (fsize < 0) {
		fclose(fp);
		elf_load_fail(elf, error, error_size, "cannot tell file size");
		return false;
	}
	rewind(fp);

	size_t file_size = (size_t)fsize;
	uint8_t *file = malloc(file_size > 0 ? file_size : 1);
	if (!file) {
		fclose(fp);
		elf_load_fail(elf, error, error_size, "out of memory");
		return false;
	}
	if (file_size > 0 && fread(file, 1, file_size, fp) != file_size) {
		fclose(fp);
		free(file);
		elf_load_fail(elf, error, error_size, "cannot read file");
		return false;
	}
	fclose(fp);

	elf->file = file;
	elf->file_size = file_size;

	// The ELF header is 52 bytes for a 32-bit file.
	if (file_size < 52) {
		elf_load_fail(elf, error, error_size, "file too small for ELF header");
		return false;
	}

	// Magic: 7F 'E' 'L' 'F'.
	if (file[0] != 0x7F || file[1] != 'E' || file[2] != 'L' || file[3] != 'F') {
		elf_load_fail(elf, error, error_size, "not an ELF file");
		return false;
	}
	// EI_CLASS must be 1 (32-bit).
	if (file[4] != 1) {
		elf_load_fail(elf, error, error_size, "not a 32-bit ELF");
		return false;
	}
	// EI_DATA must be 2 (big-endian).
	if (file[5] != 2) {
		elf_load_fail(elf, error, error_size, "not big-endian");
		return false;
	}

	uint32_t e_shoff = elf_be32(file + 32);
	uint16_t e_shentsize = elf_be16(file + 46);
	uint16_t e_shnum = elf_be16(file + 48);
	uint16_t e_shstrndx = elf_be16(file + 50);

	if (e_shentsize != 40) {
		elf_load_fail(elf, error, error_size, "bad section header entry size");
		return false;
	}

	// The section header table must lie inside the file.
	if ((uint64_t)e_shoff + (uint64_t)e_shnum * 40 > file_size) {
		elf_load_fail(elf, error, error_size, "section header table out of bounds");
		return false;
	}

	elf_section_t *sections = NULL;
	if (e_shnum > 0) {
		sections = calloc(e_shnum, sizeof(elf_section_t));
		if (!sections) {
			elf_load_fail(elf, error, error_size, "out of memory");
			return false;
		}
	}
	elf->sections = sections;
	elf->section_count = e_shnum;

	// Parse each section header.
	for (uint32_t i = 0; i < e_shnum; i++) {
		const uint8_t *sh = file + e_shoff + (size_t)i * 40;
		sections[i].type = elf_be32(sh + 4);
		sections[i].flags = elf_be32(sh + 8);
		sections[i].addr = elf_be32(sh + 12);
		sections[i].offset = elf_be32(sh + 16);
		sections[i].size = elf_be32(sh + 20);
		sections[i].link = elf_be32(sh + 24);
		sections[i].info = elf_be32(sh + 28);
		// sh_addralign is at offset 32, not stored in the struct.
		sections[i].entsize = elf_be32(sh + 36);
		sections[i].name = NULL;
		sections[i].data = NULL;

		// For non-NOBITS sections with non-zero size, the bytes must be in the file.
		if (sections[i].type != ELF_SHT_NOBITS && sections[i].size != 0) {
			if ((uint64_t)sections[i].offset + sections[i].size > file_size) {
				elf_load_fail(elf, error, error_size, "section data out of bounds");
				return false;
			}
			sections[i].data = file + sections[i].offset;
		}
	}

	// Validate the section name string table.
	if (e_shstrndx >= e_shnum) {
		elf_load_fail(elf, error, error_size, "bad section name string table index");
		return false;
	}
	// Its bytes were bounds-checked with every section's; a SHT_NOBITS one has a size but no bytes.
	const elf_section_t *shstrtab = &sections[e_shstrndx];
	if (shstrtab->data == NULL && shstrtab->size != 0) {
		elf_load_fail(elf, error, error_size, "section name string table has no bytes");
		return false;
	}
	const uint8_t *shstrtab_data = shstrtab->data;
	uint32_t shstrtab_size = shstrtab->size;

	// Resolve each section's name.
	for (uint32_t i = 0; i < e_shnum; i++) {
		uint32_t sh_name = elf_be32(file + e_shoff + (size_t)i * 40);
		if (sh_name == 0) {
			sections[i].name = "";
		} else {
			if (sh_name >= shstrtab_size) {
				elf_load_fail(elf, error, error_size, "bad section name");
				return false;
			}
			// There must be a NUL between sh_name and the end of the string table.
			if (!memchr(shstrtab_data + sh_name, 0, shstrtab_size - sh_name)) {
				elf_load_fail(elf, error, error_size, "bad section name");
				return false;
			}
			sections[i].name = (const char *)shstrtab_data + sh_name;
		}
	}

	// Find the first SHT_SYMTAB section and parse its symbols.
	for (uint32_t i = 0; i < e_shnum; i++) {
		if (sections[i].type != ELF_SHT_SYMTAB)
			continue;

		if (sections[i].entsize != 16 || sections[i].size % 16 != 0) {
			elf_load_fail(elf, error, error_size, "bad symbol table entry size");
			return false;
		}

		uint32_t sym_count = sections[i].size / 16;
		elf_symbol_t *symbols = NULL;
		if (sym_count > 0) {
			symbols = calloc(sym_count, sizeof(elf_symbol_t));
			if (!symbols) {
				elf_load_fail(elf, error, error_size, "out of memory");
				return false;
			}
		}
		elf->symbols = symbols;
		elf->symbol_count = sym_count;

		// The symbol names come from the string table sh_link points to.
		uint32_t strndx = sections[i].link;
		if (strndx >= e_shnum) {
			elf_load_fail(elf, error, error_size, "bad symbol string table index");
			return false;
		}
		const elf_section_t *symstrtab = &sections[strndx];
		if ((symstrtab->data == NULL && symstrtab->size != 0) || (sections[i].data == NULL && sym_count > 0)) {
			elf_load_fail(elf, error, error_size, "symbol table has no bytes");
			return false;
		}
		const uint8_t *symstrtab_data = symstrtab->data;
		uint32_t symstrtab_size = symstrtab->size;

		const uint8_t *sym_data = sections[i].data;
		for (uint32_t j = 0; j < sym_count; j++) {
			const uint8_t *st = sym_data + (size_t)j * 16;
			uint32_t st_name = elf_be32(st);
			symbols[j].value = elf_be32(st + 4);
			symbols[j].size = elf_be32(st + 8);
			uint8_t st_info = st[12];
			symbols[j].type = st_info & 0xF;
			symbols[j].bind = st_info >> 4;
			symbols[j].shndx = elf_be16(st + 14);

			if (st_name == 0) {
				symbols[j].name = "";
			} else {
				if (st_name >= symstrtab_size) {
					elf_load_fail(elf, error, error_size, "bad symbol name");
					return false;
				}
				if (!memchr(symstrtab_data + st_name, 0, symstrtab_size - st_name)) {
					elf_load_fail(elf, error, error_size, "bad symbol name");
					return false;
				}
				symbols[j].name = (const char *)symstrtab_data + st_name;
			}
		}
		break; // Only the first SHT_SYMTAB.
	}

	return true;
}

void elf_free(elf_t *elf)
{
	free(elf->symbols);
	free(elf->sections);
	free(elf->file);
	memset(elf, 0, sizeof(*elf));
}

const elf_section_t *elf_section_find(const elf_t *elf, const char *name)
{
	if (!elf || !elf->sections)
		return NULL;
	for (uint32_t i = 0; i < elf->section_count; i++) {
		if (strcmp(elf->sections[i].name, name) == 0)
			return &elf->sections[i];
	}
	return NULL;
}
