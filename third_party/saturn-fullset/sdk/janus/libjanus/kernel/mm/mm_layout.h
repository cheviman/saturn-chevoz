/**
 *    Name:         mm_layout.h
 *    Description:  The contract between Janus's heaps and a reader outside the program (cheviman/saturn-chevoz#263):
 *                  where each heap's handle is, how its blocks lie, and which functions allocate. The native emulator
 *                  reads the heaps with it and nothing else, so the program pays nothing. sdk/tests/mm_layout checks
 *                  it against tlsf.c. A change to any of it raises MM_LAYOUT_VERSION.
 *    Version:      1
 *    Created:      26-12-2026
 *    Modified:     26-12-2026
 *    Author:       Sebastian Toyos
 */

#ifndef _JANUS_KERNEL_MM_MM_LAYOUT_H_
#define _JANUS_KERNEL_MM_MM_LAYOUT_H_

/// @file
/// @brief The layout of Janus's heaps, for a reader outside the program. Plain constants: no code, no includes.

/// @brief The version of this contract.
#define MM_LAYOUT_VERSION			1
/* An absolute symbol of the ELF (no byte of the program) whose value is the version the program was built with
 * (kernel/mm/internal.c). A C name: the SH ABI puts one more '_' before it. */
/// @brief The ELF symbol holding the program's version.
#define MM_LAYOUT_VERSION_SYMBOL		"__mm_layout_version"

/* One variable per heap holding its tlsf_t, the address of TLSF's control structure; 0 while the heap isn't made.
 * The program's is made by __mm_init, the others by their first allocation. */
/// @brief The variable holding the program's heap.
#define MM_LAYOUT_SYMBOL_USER			"_mm_user_tlsf"
/// @brief The variable holding low work RAM's heap.
#define MM_LAYOUT_SYMBOL_LWRAM			"_mm_lwram_tlsf"
/// @brief The variable holding the RAM cartridge's heap.
#define MM_LAYOUT_SYMBOL_DRAM_CART		"_mm_dram_cart_tlsf"

/* TLSF on the SH-2: 4-byte words, second-level lists 2^5, block sizes below 2^30 (tlsf.c). */
/// @brief Bytes of TLSF's word.
#define MM_LAYOUT_WORD				4
/// @brief TLSF's second-level lists.
#define MM_LAYOUT_SL_INDEX_COUNT		32
/// @brief TLSF's first levels.
#define MM_LAYOUT_FL_INDEX_COUNT		24

/* TLSF's control structure: block_null (4 words), the first-level bitmap, a second-level bitmap per first level and
 * a list head per pair of the two. The pool follows it. */
/// @brief Bytes of TLSF's control structure.
#define MM_LAYOUT_CONTROL_SIZE(word, fl_count, sl_count) \
	(4 * (word) + 4 + 4 * (fl_count) + (word) * (fl_count) * (sl_count))
/// @brief Bytes of the control structure in these heaps.
#define MM_LAYOUT_TLSF_CONTROL_SIZE \
	MM_LAYOUT_CONTROL_SIZE(MM_LAYOUT_WORD, MM_LAYOUT_FL_INDEX_COUNT, MM_LAYOUT_SL_INDEX_COUNT)

/* The blocks. The first one's size word is at control + control size. Each block is a size word and then `size`
 * bytes (size = the word without its two low bits); the caller's pointer is the word past the size word, and the next
 * size word is `size` bytes past that pointer. A size word of size 0 ends the pool.
 * Bit 0 of the word: the block is free. Bit 1: the one before it is. */
/// @brief A size word's bit: the block is free.
#define MM_LAYOUT_BLOCK_FREE_BIT		1
/// @brief A size word's bit: the block before is free.
#define MM_LAYOUT_BLOCK_PREV_FREE_BIT		2
/// @brief A size word's bits that aren't the size.
#define MM_LAYOUT_BLOCK_FLAG_BITS		3

/* The functions a program allocates with, as X(C name, the argument that receives the block's address, or -1 when the
 * function returns it). A reader that follows their entry and return knows who asked for each block. A function that
 * a build inlined away is simply not in the ELF. */
/// @brief The functions that allocate, as X(name, argument).
#define MM_LAYOUT_ALLOCATORS(X) \
	X("malloc", -1) X("calloc", -1) X("realloc", -1) X("memalign", -1) X("posix_memalign", 0) \
	X("__user_malloc", -1) X("__user_realloc", -1) X("__user_memalign", -1) \
	X("lwram_malloc", -1) X("lwram_realloc", -1) X("lwram_memalign", -1) \
	X("dram_cart_malloc", -1) X("dram_cart_realloc", -1) X("dram_cart_memalign", -1) \
	X("__janus_tlsf_malloc", -1) X("__janus_tlsf_realloc", -1) X("__janus_tlsf_memalign", -1)

#endif /* _JANUS_KERNEL_MM_MM_LAYOUT_H_ */
