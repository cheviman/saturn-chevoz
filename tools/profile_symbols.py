#!/usr/bin/env python3
# Name:         profile_symbols.py
# Description:  chevoz_headless --profile's file summed by symbol (#229): each PC's cycles, instructions, fetch misses,
#               idle and exception cycles go to the function of the ELF whose range holds it, per SH-2. The symbols
#               come from the toolchain's nm, as the SDK's tests read them (saturn-fullset's sdk/tests/bss_overflow.py,
#               nm_symbols): no ELF reader of its own.
# Version:      0.1.0
# Created:      21-12-2026
# Modified:     21-12-2026
# Author:       Sebastian Toyos
#
#     py tools/profile_symbols.py <profile> <program.elf> [--nm <nm>] [--cpu master|slave] [--top <n>]
#
# Prints, per CPU, one line per symbol by cycles, most first: cycles, their share of the CPU's cycles in the frame,
# instructions, fetch misses, idle cycles, exception cycles, the name. A PC no symbol's range holds is summed as
# "(no symbol)": code outside the ELF (the BIOS, a copy made at run time) or between its symbols. The last line of
# each CPU is its total, which is its line in --counts for that frame.
# --nm: the toolchain's nm (an SDK build's CMakeCache.txt has it as CMAKE_NM); without it, the first of
# sh2eb-elf-nm, sh-elf-nm, sh2-elf-nm, llvm-nm and nm found on the PATH.
#
# A symbol's range is its address and the size nm -S gives it; a symbol with no size (an assembler label) reaches the
# next symbol. An address is compared on its 29 low bits: the SH-2's partitions (SH7604 hardware manual, table 8.2,
# p. 216) put the same memory at 0x0xxxxxxx (cacheable) and 0x2xxxxxxx (cache-through), and the ELF names one of them.

import argparse
import bisect
import shutil
import subprocess
import sys

ADDRESS_BITS = 0x1FFFFFFF
NM_NAMES = ["sh2eb-elf-nm", "sh-elf-nm", "sh2-elf-nm", "llvm-nm", "nm"]
# The kinds nm gives code and data symbols; a profile's PCs land in code, but a program may run code from .data.
KINDS = set("TtWwDdBbRrAa")
# How many symbols below the address are looked at for one whose range reaches it.
NESTED = 16
COLUMNS = ["instructions", "cycles", "fetch_misses", "idle", "exceptions"]


def read_profile(path):
	"""([(cpu, pc, {column: count})], {cpu: {column: total}}) from a --profile file."""
	rows = []
	totals = {}
	with open(path, encoding="ascii") as f:
		for line in f:
			if line.startswith("#") or not line.strip():
				continue
			fields = line.split()
			if len(fields) != 7:
				raise SystemExit(f"{path}: not a --profile line: {line.rstrip()}")
			cpu = fields[0]
			counts = dict(zip(COLUMNS, (int(v) for v in fields[2:])))
			rows.append((cpu, int(fields[1], 16), counts))
			total = totals.setdefault(cpu, dict.fromkeys(COLUMNS, 0))
			for c in COLUMNS:
				total[c] += counts[c]
	return rows, totals


def find_nm(given):
	if given:
		return given
	for name in NM_NAMES:
		found = shutil.which(name)
		if found:
			return found
	raise SystemExit("no nm found: give --nm (an SDK build's CMakeCache.txt has it as CMAKE_NM)")


def read_symbols(nm, elf):
	"""[(start, end, name)] sorted by start, from nm -S -n."""
	r = subprocess.run([nm, "-S", "-n", "--defined-only", str(elf)], capture_output=True, text=True)
	if r.returncode != 0:
		raise SystemExit(f"{nm} {elf}: {r.stderr.strip()}")
	found = []
	for line in r.stdout.splitlines():
		f = line.split()
		if len(f) == 4 and f[2] in KINDS:
			found.append((int(f[0], 16) & ADDRESS_BITS, int(f[1], 16), f[3]))
		elif len(f) == 3 and f[1] in KINDS:
			found.append((int(f[0], 16) & ADDRESS_BITS, None, f[2]))
	found.sort(key=lambda s: s[0])
	symbols = []
	for i, (start, size, name) in enumerate(found):
		if size is None:
			following = [s for s, _, _ in found[i + 1:] if s > start]
			end = following[0] if following else start + 1
		else:
			end = start + size
		if end > start:
			symbols.append((start, end, name))
	return symbols


def symbol_of(symbols, starts, pc):
	"""The name of the symbol whose range holds pc: the last one starting at or below it that reaches it, so a symbol
	inside another's range (a label in a function) is the one named."""
	address = pc & ADDRESS_BITS
	i = bisect.bisect_right(starts, address) - 1
	for j in range(i, max(i - NESTED, -1), -1):
		start, end, name = symbols[j]
		if start <= address < end:
			return name
	return "(no symbol)"


def main():
	parser = argparse.ArgumentParser(description="chevoz_headless --profile summed by the ELF's symbols (#229)")
	parser.add_argument("profile")
	parser.add_argument("elf")
	parser.add_argument("--nm")
	parser.add_argument("--cpu", choices=["master", "slave"])
	parser.add_argument("--top", type=int, default=0, help="only the first n symbols of each CPU (0: all)")
	args = parser.parse_args()

	rows, totals = read_profile(args.profile)
	symbols = read_symbols(find_nm(args.nm), args.elf)
	starts = [s[0] for s in symbols]

	by_cpu = {}
	for cpu, pc, counts in rows:
		if args.cpu and cpu != args.cpu:
			continue
		sums = by_cpu.setdefault(cpu, {})
		name = symbol_of(symbols, starts, pc)
		into = sums.setdefault(name, dict.fromkeys(COLUMNS, 0))
		for c in COLUMNS:
			into[c] += counts[c]

	for cpu in ("master", "slave"):
		if cpu not in by_cpu:
			continue
		total = totals[cpu]
		print(f"{cpu}: {total['cycles']} cycles, {total['instructions']} instructions in the frame")
		print(f"{'cycles':>10} {'share':>7} {'instr':>9} {'misses':>7} {'idle':>9} {'except':>7}  symbol")
		ranked = sorted(by_cpu[cpu].items(), key=lambda kv: (-kv[1]["cycles"], kv[0]))
		if args.top > 0:
			ranked = ranked[:args.top]
		for name, s in ranked:
			share = 100.0 * s["cycles"] / total["cycles"] if total["cycles"] else 0.0
			print(f"{s['cycles']:>10} {share:>6.2f}% {s['instructions']:>9} {s['fetch_misses']:>7} {s['idle']:>9} {s['exceptions']:>7}  {name}")
		print(f"{total['cycles']:>10} {100.0 if total['cycles'] else 0.0:>6.2f}% {total['instructions']:>9} {total['fetch_misses']:>7} {total['idle']:>9} {total['exceptions']:>7}  (total)")
		print()
	return 0


if __name__ == "__main__":
	sys.exit(main())
