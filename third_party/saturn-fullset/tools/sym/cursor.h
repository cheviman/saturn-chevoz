/**
 *    Name:         cursor.h
 *    Description:  A big-endian cursor over a section's bytes, every read bounds-checked: what the
 *                  DWARF readers (dwarf_frame.c, dwarf_line.c) read their sections with.
 *    Version:      0.1.0
 *    Created:      19-11-2026
 *    Modified:     19-11-2026
 *    Author:       Sebastian Toyos
 */

#ifndef SATSYM_CURSOR_H
#define SATSYM_CURSOR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

// A failed read sets bad and every read after it fails too, so a caller may check once after several
// reads. static inline: each reader uses the ones it needs and the rest cost nothing.
typedef struct cursor {
	const uint8_t *p;
	const uint8_t *end;
	bool bad;
} cursor_t;

static inline bool cr_u8(cursor_t *c, uint8_t *out) {
	if (c->bad || c->p >= c->end) { c->bad = true; return false; }
	*out = *c->p++;
	return true;
}

static inline bool cr_u16(cursor_t *c, uint16_t *out) {
	if (c->bad || (size_t)(c->end - c->p) < 2u) { c->bad = true; return false; }
	*out = (uint16_t)((uint16_t)c->p[0] << 8 | c->p[1]);
	c->p += 2;
	return true;
}

static inline bool cr_u32(cursor_t *c, uint32_t *out) {
	if (c->bad || (size_t)(c->end - c->p) < 4u) { c->bad = true; return false; }
	*out = (uint32_t)c->p[0] << 24 | (uint32_t)c->p[1] << 16 | (uint32_t)c->p[2] << 8 | c->p[3];
	c->p += 4;
	return true;
}

static inline bool cr_uleb(cursor_t *c, uint32_t *out) {
	uint32_t v = 0, shift = 0;
	bool trunc = false;
	for (;;) {
		uint8_t b;
		if (!cr_u8(c, &b)) return false;
		if (shift < 32) v |= (uint32_t)(b & 0x7f) << shift;
		else trunc = true;
		shift += 7;
		if (!(b & 0x80)) break;
		if (shift > 63) {
			//ok, 18-11-2026: consume the rest of a long encoding without overflowing
			while (c->p < c->end) { uint8_t x; if (!cr_u8(c, &x)) return false; if (!(x & 0x80)) break; }
			break;
		}
	}
	*out = trunc ? 0xffffffff : v;
	return true;
}

static inline bool cr_sleb(cursor_t *c, int32_t *out) {
	uint32_t v = 0, shift = 0;
	bool trunc = false;
	for (;;) {
		uint8_t b;
		if (!cr_u8(c, &b)) return false;
		if (shift < 32) v |= (uint32_t)(b & 0x7f) << shift;
		else trunc = true;
		shift += 7;
		if (!(b & 0x80)) {
			//ok, 18-11-2026: sign-extend by filling all bits at and above the sign position
			if (shift < 32 && (b & 0x40))
				v |= ~((1u << shift) - 1);
			break;
		}
		if (shift > 63) {
			//ok, 18-11-2026: consume the rest of a long encoding without overflowing
			while (c->p < c->end) { uint8_t x; if (!cr_u8(c, &x)) return false; if (!(x & 0x80)) break; }
			break;
		}
	}
	*out = trunc ? 0 : (int32_t)v;
	return true;
}

#endif
