/*
 * Name:         mem.c
 * Description:  The two library functions the compiler calls on its own in a freestanding build (#180). Built with
 *               -fno-tree-loop-distribute-patterns, which keeps their loops from becoming calls to themselves.
 * Version:      0.1.0
 * Created:      26-12-2026
 * Modified:     26-12-2026
 * Author:       Sebastian Toyos
 */
#include <stddef.h>

void *memcpy(void *to, const void *from, size_t n)
{
	unsigned char *d = to;
	const unsigned char *s = from;
	while (n--)
		*d++ = *s++;
	return to;
}

void *memset(void *to, int value, size_t n)
{
	unsigned char *d = to;
	while (n--)
		*d++ = (unsigned char)value;
	return to;
}
