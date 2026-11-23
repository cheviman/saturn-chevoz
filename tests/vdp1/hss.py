#	Name:         hss.py
#	Description:  The columns of the character that a sprite reduced with high-speed shrink samples, worked out
#	              from the VDP1 User's Manual ST-013-R3 (#133): HSS, CMDPMOD bit 12 (p.81), samples only the dots
#	              at even or odd coordinates of the character (FBCR's EOS, p.44) on lines to be reduced, and
#	              Figure 6.5 (p.82) shows the dots an 8-dot character gives drawn 3 to 10 dots wide, with HSS
#	              off, and on with each EOS. The script first checks its rules against every row of the figure
#	              and stops if one differs; then it writes the case file emu/tests/vdp1/hss.cpp reads:
#	                  py emu/tests/vdp1/hss.py build/vdp1-hss.txt
#	              Each line is one sprite: the command (1 scaled, 2 distorted), the character's width W in
#	              dots, the sprite's width n in dots, EOS, horizontal flip, and the n columns of the character
#	              the sprite's dots show, left to right.
#	Version:      0.1.0
#	Created:      23-11-2026
#	Modified:     23-11-2026
#	Author:       Sebastian Toyos

import sys

# Figure 6.5 (p.82), the dots of an 8-dot character drawn n dots wide, by its column numbers. Each row of the
# figure is one row of the character at one size; only the columns are written here.
FIGURE_W = 8
FIGURE_HSS_OFF = {
	3: [1, 4, 6],
	4: [1, 3, 5, 7],
	5: [0, 2, 4, 5, 7],
	6: [0, 2, 3, 4, 6, 7],
	7: [0, 1, 2, 4, 5, 6, 7],
	8: [0, 1, 2, 3, 4, 5, 6, 7],
	9: [0, 1, 2, 3, 3, 4, 5, 6, 7],
	10: [0, 1, 2, 2, 3, 4, 5, 5, 6, 7],
}
FIGURE_HSS_EOS0 = {
	3: [0, 4, 6],
	4: [0, 2, 4, 6],
	5: [0, 2, 2, 4, 6],
	6: [0, 2, 2, 4, 4, 6],
	7: [0, 0, 2, 2, 4, 4, 6],
	8: FIGURE_HSS_OFF[8],
	9: FIGURE_HSS_OFF[9],
	10: FIGURE_HSS_OFF[10],
}
FIGURE_HSS_EOS1 = {
	3: [1, 5, 7],
	4: [1, 3, 5, 7],
	5: [1, 3, 3, 5, 7],
	6: [1, 3, 3, 5, 5, 7],
	7: [1, 1, 3, 3, 5, 5, 7],
	8: FIGURE_HSS_OFF[8],
	9: FIGURE_HSS_OFF[9],
	10: FIGURE_HSS_OFF[10],
}

CMD_SCALED = 1
CMD_DISTORTED = 2


def scale(m, n):
	"""The dots of an m-dot line drawn n dots wide, as Figure 6.5's rows draw them: reduced (n < m), each dot
	takes the centre of its share, floor((2k + 1) * m / (2n)); enlarged (n > m), the dot nearest k * (m - 1) /
	(n - 1), a half going to the lower one, so the first and the last dots are drawn."""
	if n <= m:
		return [((2 * k + 1) * m) // (2 * n) for k in range(n)]
	out = []
	for k in range(n):
		num = 2 * k * (m - 1) - (n - 1)	# round half down = ceil(x - 1/2)
		den = 2 * (n - 1)
		out.append(-((-num) // den))
	return out


def hss_columns(w, n, eos, flip):
	"""A line of a W-dot character drawn n < W dots wide with HSS on: only the W/2 dots of EOS's parity
	(p.81), drawn as a W/2-dot line n wide. Flip mirrors the line; the parity is the character's own (the
	original picture's coordinates, p.81)."""
	cols = [2 * s + eos for s in scale(w // 2, n)]
	if flip:
		cols = [w - 1 - (2 * s + (eos ^ 1)) for s in scale(w // 2, n)]
	return cols


def check_figure():
	bad = 0
	for n, cols in FIGURE_HSS_OFF.items():
		if scale(FIGURE_W, n) != cols:
			print(f"HSS off, n={n}: rule {scale(FIGURE_W, n)}, figure {cols}")
			bad += 1
	for eos, rows in ((0, FIGURE_HSS_EOS0), (1, FIGURE_HSS_EOS1)):
		for n, cols in rows.items():
			got = hss_columns(FIGURE_W, n, eos, 0) if n < FIGURE_W else scale(FIGURE_W, n)
			if got != cols:
				print(f"HSS on, EOS {eos}, n={n}: rule {got}, figure {cols}")
				bad += 1
	return bad


# The sprites: every reduced width of an 8, 16 and 32-dot character, and some of a 64-dot one
SIZES = [(8, n) for n in range(1, 8)] + [(16, n) for n in range(1, 16)] + [(32, n) for n in range(1, 32)] \
	+ [(64, n) for n in (1, 2, 3, 5, 7, 11, 20, 31, 32, 33, 40, 47, 50, 63)]


def main():
	if len(sys.argv) != 2:
		print("usage: hss.py <case file>")
		return 2
	bad = check_figure()
	if bad:
		print(f"{bad} rows of Figure 6.5 differ from the rules: no case file written")
		return 1
	rows = sum(len(t) for t in (FIGURE_HSS_OFF, FIGURE_HSS_EOS0, FIGURE_HSS_EOS1))
	lines = []
	for cmd in (CMD_SCALED, CMD_DISTORTED):
		for w, n in SIZES:
			for eos in (0, 1):
				for flip in (0, 1):
					cols = hss_columns(w, n, eos, flip)
					lines.append(" ".join(str(v) for v in [cmd, w, n, eos, flip] + cols))
	with open(sys.argv[1], "w", newline="\n") as f:
		f.write("\n".join(lines) + "\n")
	print(f"Figure 6.5: {rows} rows as the rules give them; {len(lines)} sprites written to {sys.argv[1]}")
	return 0


if __name__ == "__main__":
	sys.exit(main())
