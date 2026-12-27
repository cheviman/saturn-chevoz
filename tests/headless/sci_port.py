#!/usr/bin/env python3
"""
Name:         sci_port.py
Description:  chevoz_headless --sci-port (#348): this program is the PC at the other end of both SH-2s' SCI over TCP,
              and sci/program.c echoes its bytes, polling and from RXI. A client that leaves and another that comes
              find the program still echoing. With --sci-port and nobody connected a run is the one without it: the same
              frame hashes and the same SCI text.
Version:      0.1.0
Created:      26-12-2026
Modified:     26-12-2026
Author:       Sebastian Toyos

Usage: sci_port.py <chevoz_headless> <sh2eb-elf-gcc> <sh2eb-elf-objcopy> <work folder>
"""

import socket
import subprocess
import sys
import threading
import time
from pathlib import Path

import sci_common as sci

ENQ, ACK = b"\x05", b"\x06"
WAIT = 60.0


def connect(port):
	return socket.create_connection(("127.0.0.1", port), timeout=WAIT)


def until_ready(link):
	"""ENQ until the program answers: what comes while its receiver is off is lost, as on a cable."""
	link.settimeout(0.2)
	end = time.monotonic() + WAIT
	while time.monotonic() < end:
		link.sendall(ENQ)
		try:
			if ACK in link.recv(64):
				break
		except socket.timeout:
			pass
	# The answers to the other ENQs still on their way.
	try:
		while link.recv(64):
			pass
	except socket.timeout:
		pass
	link.settimeout(WAIT)


def exchange(link, data):
	link.sendall(data)
	got = b""
	try:
		while len(got) < len(data):
			piece = link.recv(4096)
			if not piece:
				break
			got += piece.replace(ACK, b"")    # an ENQ's late answer
	except socket.timeout:
		pass
	return got


def main():
	headless, gcc, objcopy, work = sys.argv[1], sys.argv[2], sys.argv[3], Path(sys.argv[4])
	disc = sci.empty_disc(work)
	for name, defines in (("poll", []), ("rxi", ["RXI"])):
		rom = sci.build(gcc, objcopy, work, name, *defines)
		out = work / (name + ".out")
		proc = subprocess.Popen(sci.command(headless, disc, rom, 1000000, "--sci-port", "master:0,slave:0",
			"--sci-out", out, "--sci-until", "BYE"), stdout=subprocess.DEVNULL, stderr=subprocess.PIPE, text=True,
			errors="replace")
		ports, said = {}, []

		def listen():
			for line in proc.stderr:
				said.append(line)
				words = line.split()
				if line.startswith("SCI: ") and "listening" in words:
					ports[words[1]] = int(words[-1].rsplit(":", 1)[1])

		reader = threading.Thread(target=listen, daemon=True)
		reader.start()
		try:
			end = time.monotonic() + WAIT
			while len(ports) < 2 and time.monotonic() < end and proc.poll() is None:
				time.sleep(0.01)
			if len(ports) < 2:
				raise RuntimeError("no ports: " + "".join(said[-20:]))
			links = {cpu: connect(ports[cpu]) for cpu in ("master", "slave")}
			block = bytes(i for i in range(256) if i not in (ENQ[0], ACK[0], ord("#")))
			for cpu, link in links.items():
				until_ready(link)
				got = exchange(link, block)
				sci.check(got == block, "%s_%s_echoes_over_tcp" % (name, cpu), "%d of %d" % (len(got), len(block)))
			links["master"].close()
			links["master"] = connect(ports["master"])
			got = exchange(links["master"], b"another client\n")
			sci.check(got == b"another client\n", name + "_a_client_leaves_and_another_comes", got)
			links["master"].sendall(b"\nBYE\n")
			proc.wait(WAIT)
			sci.check(proc.returncode == 0 and sci.text_of(sci.sci_out(out)["master"]).endswith(b"\nBYE\n"),
				name + "_sci_out_has_it_too", proc.returncode)
		finally:
			if proc.poll() is None:
				proc.kill()
				proc.wait()

	# Nobody connected.
	runs = {}
	for name, options in (("without", []), ("with", ["--sci-port", "master:0,slave:0"])):
		rom = work / "rxi.bin"
		sci.run(headless, disc, rom, 30, "--frame-hashes", work / (name + ".hashes"), "--sci-out", work / (name + ".sci"), *options)
		runs[name] = ((work / (name + ".hashes")).read_bytes(), (work / (name + ".sci")).read_bytes())
	sci.check(len(runs["without"][0].splitlines()) == 30 and runs["with"] == runs["without"], "nobody_connected_changes_nothing")
	return 1 if sci.failures else 0


if __name__ == "__main__":
	sys.exit(main())
