#!/usr/bin/env python3
"""
Name:         sci_dma.py
Description:  The DMAC takes the SCI's requests (#352): sci/program.c built with -DDMA takes a block from the line on
              RXI and sends it back on TXI, on the master and on the slave, fed by --sci-in (the characters back to
              back) and by --sci-port. The CPU takes no RXI and one TXI, the one after the DMAC's last byte. The control
              is the same program with the request not selected, which sends no block back.
Version:      0.1.0
Created:      27-12-2026
Modified:     27-12-2026
Author:       Sebastian Toyos

Usage: sci_dma.py <chevoz_headless> <sh2eb-elf-gcc> <sh2eb-elf-objcopy> <work folder>
"""

import subprocess
import sys
import threading
import time
from pathlib import Path

import sci_common as sci
import sci_port as port

FRAMES = 30
BYTES = 200              # program.c's DMA_BYTES
FIRST = 1000000
REPORT = b"r0t1"


def block(cpu):
	return bytes((i * 11 + (0 if cpu == "master" else 77)) & 0xFF for i in range(BYTES))


def from_file(headless, disc, rom, work, name):
	text = []
	for cpu in ("master", "slave"):
		cycle = FIRST
		text.append("2 %s %d %02x" % (cpu, cycle, ord(">")))
		cycle += 4 * sci.CHARACTER
		for byte in block(cpu):
			text.append("2 %s %d %02x" % (cpu, cycle, byte))
			cycle += sci.CHARACTER
	(work / (name + ".in")).write_text("\n".join(text) + "\n", encoding="ascii")
	sci.run(headless, disc, rom, FRAMES, "--sci-in", work / (name + ".in"), "--sci-out", work / (name + ".out"))
	return {cpu: sci.text_of(lines) for cpu, lines in sci.sci_out(work / (name + ".out")).items()}


def over_tcp(headless, disc, rom, work, name):
	proc = subprocess.Popen(sci.command(headless, disc, rom, 1000000, "--sci-port", "master:0,slave:0",
		"--sci-out", work / (name + ".out"), "--sci-until", "BYE"), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE,
		text=True, errors="replace")
	ports, said = {}, []

	def listen():
		for line in proc.stderr:
			said.append(line)
			words = line.split()
			if line.startswith("SCI: ") and "listening" in words:
				ports[words[1]] = int(words[-1].rsplit(":", 1)[1])

	threading.Thread(target=listen, daemon=True).start()
	got = {}
	try:
		end = time.monotonic() + port.WAIT
		while len(ports) < 2 and time.monotonic() < end and proc.poll() is None:
			time.sleep(0.01)
		if len(ports) < 2:
			raise RuntimeError("no ports: " + "".join(said[-20:]))
		for cpu in ("master", "slave"):
			link = port.connect(ports[cpu])
			port.until_ready(link)
			link.sendall(b">")
			head = b""
			while not head.endswith(b"+"):
				piece = link.recv(1)
				if not piece:
					raise RuntimeError("closed before '+'")
				head += piece
			link.sendall(block(cpu))
			back = b""
			try:
				while len(back) < BYTES + len(REPORT):
					piece = link.recv(4096)
					if not piece:
						break
					back += piece
			except OSError:    # the control's: nothing comes
				pass
			got[cpu] = back
			link.close()
	finally:
		proc.kill()
		proc.wait()
	return got


def main():
	headless, gcc, objcopy, work = sys.argv[1], sys.argv[2], sys.argv[3], Path(sys.argv[4])
	disc = sci.empty_disc(work)
	rom = sci.build(gcc, objcopy, work, "dma", "DMA")
	control = sci.build(gcc, objcopy, work, "dma-none", "DMA", "NO_REQUEST")
	got = from_file(headless, disc, rom, work, "file")
	for cpu in ("master", "slave"):
		sci.check(got[cpu] == b"+" + block(cpu) + REPORT, "file_%s_block_by_dmac" % cpu, (len(got[cpu]), got[cpu][-12:]))
	got = from_file(headless, disc, control, work, "file-none")
	sci.check(got["master"] == b"+" and got["slave"] == b"+", "control_file_no_request_no_block", got)

	got = over_tcp(headless, disc, rom, work, "tcp")
	for cpu in ("master", "slave"):
		sci.check(got[cpu] == block(cpu) + REPORT, "tcp_%s_block_by_dmac" % cpu, (len(got[cpu]), got[cpu][-12:]))
	port.WAIT = 10.0    # the control waits for what doesn't come
	got = over_tcp(headless, disc, control, work, "tcp-none")
	sci.check(not got["master"] and not got["slave"], "control_tcp_no_request_no_block", got)
	return 1 if sci.failures else 0


if __name__ == "__main__":
	sys.exit(main())
