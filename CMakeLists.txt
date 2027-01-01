# Name:         CMakeLists.txt
# Description:  The native debugging emulator: the core as a library, its tests, and the CD block's SH-1 board (#178).
# Version:      0.8.43
# Created:      16-11-2026
# Modified:     27-12-2026 (0.8.43: sh2_counted_wait, #372), 27-12-2026 (0.8.42: cd_settings, #365), 27-12-2026 (0.8.41: cart_backup_keep, #358), 27-12-2026 (0.8.37: headless_host_names, #356), 27-12-2026 (0.8.36: test_app_host_names and app_host_names_window, #356), 27-12-2026 (#355, netlink.cpp and cart_netlink), 27-12-2026 (#143, CHEVOZ_PGO with MSVC, test_app_dev_panel; 0.8.35: #354, cd_board_ring and cd_board_seek; 0.8.34: #353, scu_dsp_data_port; 0.8.33: #352, headless_sci_dma), 26-12-2026 (0.8.32: #348, sci_serial.cpp, sh2_sci_rx and headless_sci_echo, _port and _link; 0.8.31: #347, machine_ccr_flush; 0.8.30: #307, machine_dual_bus; 0.8.29: #93, chevoz_libretro; 0.8.28: #224, scu_dsp_time; 0.8.27: #208, cd_conformance and cd_conformance_sections), 22-12-2026 (0.8.26: #329, vdp1_vbe_time; 0.8.25: #284, cd_seek; 0.8.24: #137, test_app_setup; 0.8.23: #328, scsp/ring_watch.cpp and machine_dsp_ring_watch), 21-12-2026 (0.8.22: #262, ui_video.cpp in the window's development layer, and test_app_video; 0.8.21: #314, scu_dma_end_held; 0.8.20: #262, debug/video.cpp, debug_video and debug_video_samples; 0.8.19: #34, se_live.cpp and se_live_channel.cpp, and debug_se_live; 0.8.18: the headless's replay.cpp and test_replay, #261; 0.8.17: #299, cd_drive_disc; 0.8.16: #311, cd_read_file and CHEVOZ_ASAN; 0.8.15: #265, debug_write_back; 0.8.14: the headless's cpu_counts.cpp, #292 and #229; 0.8.13: test_sh2_counts, #229 and #292; 0.8.12: #241, scu_dsp_dma_program; 0.8.11: #240, scu_dsp_dma_zero_count; 0.8.10: #267, machine_slave_clock; 0.8.9: builds with no saturn-fullset beside it, its files copied in third_party/saturn-fullset
#               and checked by fullset_copies; the stamp's paths from chevoz's root, #300),
#               18-12-2026 (0.8.8: the patches go on copies in the build folder, the submodules stay clean, #294; 0.8.7: SDL's patch guards a lost device's uniform buffers, and Dear ImGui's patch, #293;
#               0.8.6: SDL's patch applied at configure, cmake/patches.cmake, #293),
#               16-12-2026 (0.8.5: test_app_pad_map against frame_io's --input, #260; 0.8.4: CHEVOZ_PGO=USE gives
#               Clang the profile's path, #143),
#               14-12-2026 (0.8.3: test_app_guide and test_app_bios_region, from #130's window branch of 30-11),
#               13-12-2026 (0.8.2: chevoz_headless.sources, the stamp sdk/tests checks the headless with, cheviman/saturn-fullset#748),
#               10-12-2026 (0.8.1: scu_dsp_dma_wait, #250, and machine_not_a_disc, #233; after 0.8.0's
#               headless_sci_until, --sci-until's rule, cheviman/saturn-fullset#621, and round emu-r12's 0.7.4)
# Author:       Sebastian Toyos

cmake_minimum_required(VERSION 3.20)
project(chevoz_emu LANGUAGES C CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# MSVC's runtime inside each program (#374): a folder given to someone needs no VC++ DLL and no redistributable, as
# saturn-fullset's package already builds the emulator. The default policy reaches the submodules that ask for an
# older CMake, whose objects would otherwise want the DLL's runtime.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

if(MSVC)
	add_compile_options(/W4 /permissive- /utf-8)
else()
	add_compile_options(-Wall -Wextra)
endif()

# AddressSanitizer (#311), off by default: a build of its own (cmake -B build-asan -DCHEVOZ_ASAN=ON) where a copy past a
# buffer stops the test that makes it, as cd_read_file's sizes that wrapped CdReader::readFile's buffer did.
option(CHEVOZ_ASAN "Build with AddressSanitizer" OFF)
if(CHEVOZ_ASAN)
	if(MSVC)
		add_compile_options(/fsanitize=address)
	else()
		add_compile_options(-fsanitize=address -fno-omit-frame-pointer)
		add_link_options(-fsanitize=address)
	endif()
endif()

# Profile-guided optimisation (#143), off by default: GENERATE builds programs that write a profile as they run, USE
# builds them with it. The runs in between are the builder's own discs, composing every frame (--frame-hashes), as the
# window does: code the training never ran is optimised for size (docs/decisions.md has the steps and the numbers).
# Both turn link-time optimisation on, which the profile needs. Clang (run on macOS, #143): GENERATE's programs write
# .profraw files where LLVM_PROFILE_FILE says, `llvm-profdata merge` (`xcrun llvm-profdata` on macOS) joins them into
# default.profdata in the emulator's build folder, and USE reads that file by its path, so any generator finds it.
# //? GCC's flags not run here.
# MSVC (Windows, #143): GENERATE's programs need pgort140.dll on PATH (a developer prompt's) and write a
# <program>!<n>.pgc beside each as they end; USE, in the same build folder, merges them into the program at the link. Each
# program has its own profile: chevoz (--frames --frame-hashes trains it with no window), chevoz_headless and the
# libretro core are each trained, or the untrained one gets nothing from it.
set(CHEVOZ_PGO "OFF" CACHE STRING "Profile-guided optimisation of the emulator: OFF, GENERATE or USE")
set_property(CACHE CHEVOZ_PGO PROPERTY STRINGS OFF GENERATE USE)
if(NOT CHEVOZ_PGO STREQUAL "OFF")
	if(NOT CHEVOZ_PGO MATCHES "^(GENERATE|USE)$")
		message(FATAL_ERROR "CHEVOZ_PGO is OFF, GENERATE or USE, not '${CHEVOZ_PGO}'")
	endif()
	set(CMAKE_INTERPROCEDURAL_OPTIMIZATION ON)
	if(MSVC)
		# /GENPROFILE writes the profile beside the program, /USEPROFILE reads it from there.
		if(CHEVOZ_PGO STREQUAL "GENERATE")
			add_link_options(/GENPROFILE)
		else()
			add_link_options(/USEPROFILE)
		endif()
	else()
		string(TOLOWER ${CHEVOZ_PGO} PGO_STEP)
		set(PGO_FLAG -fprofile-${PGO_STEP})
		# Clang's bare -fprofile-use reads default.profdata from the compiler's working folder: the build folder under
		# Ninja, a target's own folder under Make. The path makes it one file for every generator.
		if(CHEVOZ_PGO STREQUAL "USE" AND CMAKE_CXX_COMPILER_ID MATCHES "Clang")
			set(PGO_FLAG -fprofile-use=${CMAKE_CURRENT_BINARY_DIR}/default.profdata)
		endif()
		add_compile_options(${PGO_FLAG})
		add_link_options(${PGO_FLAG})
	endif()
endif()

# The CD block's SH-1 board (#178): LysergicWarp's Sega-Saturn-CDB-Emulator (BSD-3, C++20, no outside dependencies),
# a vendored copy of the parts the native builds (third_party/cdblock/VENDORED.md says which commit, what is left
# out and why). Its own CMakeLists.txt makes the static library cdblock, which the core links (cd/cd_board.cpp,
# #179): the CD block run low level when a firmware file is given, the high-level one otherwise.
add_subdirectory(third_party/cdblock EXCLUDE_FROM_ALL)
if(MSVC)
	target_compile_options(cdblock PRIVATE /W3)   # third-party code: not held to the emulator's /W4
	target_compile_definitions(cdblock PRIVATE _CRT_SECURE_NO_WARNINGS)   # its trace and tests use fopen
endif()

# The core: no platform dependencies, so the headless runs and the tests build anywhere.
# vdp1_worker is out: the VDP1 draws in line, on the core's clock (#146). The composition's thread is vdp2_worker,
# in chevoz_machine below (#162): the core has no threads.
add_library(chevoz_core
	src/sh2/sh2.cpp
	src/scheduler/scheduler.cpp
	src/scu/scu.cpp
	src/vdp1/vdp1.cpp
	src/vdp2/vdp2.cpp
	src/scsp/scsp.cpp
	src/scsp/ring_watch.cpp
	src/cd/cd.cpp
	src/cd/cd_board.cpp
	src/cart/cart.cpp
	src/cart/at29c010a.cpp
	src/cart/netlink.cpp
	src/m68k/m68k.cpp
	src/m68k_core/m68k_core.cpp
	src/system_bus/system_bus.cpp
	# The debugging core's reads of the register areas (#166).
	src/system_bus/system_bus_peek.cpp
	# Each chip's part of the save state (#91, machine/state_io.h).
	src/sh2/sh2_state.cpp
	src/scheduler/scheduler_state.cpp
	src/scu/scu_state.cpp
	src/vdp1/vdp1_state.cpp
	src/vdp2/vdp2_state.cpp
	src/scsp/scsp_state.cpp
	src/cart/cart_state.cpp
	src/m68k/m68k_state.cpp
	src/m68k_core/m68k_core_state.cpp
	src/system_bus/system_bus_state.cpp
)
target_include_directories(chevoz_core PUBLIC src)
target_link_libraries(chevoz_core PUBLIC cdblock)

# The headless runner and the tests besides the core. recomp/ builds the core alone (cheviman/saturn-recomp#4): its own tests are its own.
option(CHEVOZ_PROGRAMS "Build chevoz_headless and the emulator's tests" ON)
if(NOT CHEVOZ_PROGRAMS)
	return()
endif()

# What chevoz takes from saturn-fullset (#300): its files byte for byte in third_party/saturn-fullset, so a clone of
# chevoz builds with nothing beside it. tools/fullset_copies.py checks them against a saturn-fullset tree (the ctest
# fullset_copies below, when chevoz is that tree's emu/) and takes them again from one. MIT (its LICENSE there), which
# GPL v2 or later code can carry.
set(FULLSET_COPIES ${CMAKE_CURRENT_SOURCE_DIR}/third_party/saturn-fullset)

# satdisc's image builder (#15), from saturn-fullset's tools/ as it is: the headless boots a disc folder as the image
# satdisc writes from it, built in memory.
set(SATDISC_DIR ${FULLSET_COPIES}/tools/disc)
add_library(satdisc_iso STATIC ${SATDISC_DIR}/satdisc_iso.c)
set_target_properties(satdisc_iso PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(satdisc_iso PUBLIC ${SATDISC_DIR})
if(MSVC)
	target_compile_definitions(satdisc_iso PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
# satsym's ELF and .debug_line readers (#291): the debugging core's symbols and file:line, with the reader the SDK's
# crash screen and Janus use, not a second one.
set(SATSYM_DIR ${FULLSET_COPIES}/tools/sym)
add_library(satsym_read STATIC ${SATSYM_DIR}/elf.c ${SATSYM_DIR}/dwarf_line.c ${SATSYM_DIR}/dwarf_info.c)
set_target_properties(satsym_read PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(satsym_read PUBLIC ${SATSYM_DIR})
if(MSVC)
	target_compile_definitions(satsym_read PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

# Runs the emulator without a window, frame by frame (port of htmlsaturn's headless.mjs): the native
# side of the frame-by-frame comparison against the JS.
# The machine (#88): the chips wired as a console, the frame loop, the BIOS and the disc loader, moved out of the
# headless so the window runs the same one. One loader, not two.
add_library(chevoz_machine STATIC src/machine/machine.cpp src/machine/host_text.cpp src/machine/chd_disc.cpp src/machine/png.cpp
	src/headless/disc_folder.cpp src/headless/mcp_files.cpp src/headless/audio_out.cpp src/debug/debugger.cpp src/debug/program.cpp
	src/debug/proposal.cpp src/debug/symbols.cpp src/debug/gdb_stub.cpp src/debug/gdb_socket.cpp src/debug/se_live.cpp
	src/debug/se_live_channel.cpp src/debug/video.cpp src/debug/heaps.cpp src/debug/sh2_disasm.cpp src/machine/json.cpp
	src/debug/event_watch.cpp src/debug/annotator.cpp src/debug/log_taps.cpp src/debug/sci_serial.cpp
	src/vdp2_worker/vdp2_worker.cpp)
find_package(Threads REQUIRED)
target_link_libraries(chevoz_machine PUBLIC chevoz_core satdisc_iso Threads::Threads)
target_link_libraries(chevoz_machine PRIVATE satsym_read)
# The heaps' layout the reader takes (#263, debug/heaps.cpp): Janus's mm/mm_layout.h.
target_include_directories(chevoz_machine PRIVATE ${FULLSET_COPIES}/sdk/janus/libjanus/kernel/mm)
# The gdb stub's socket (cheviman/saturn-fullset#688): Winsock on Windows (MSVC takes it from gdb_socket.cpp's pragma too; MinGW needs it named).
if(WIN32)
	target_link_libraries(chevoz_machine PUBLIC ws2_32)
endif()

# CHD disc images (#89) through libchdr, a pinned submodule (BSD-3, CREDITS.md) with its own codecs: LZMA, miniz for
# deflate, its FLAC (dr_flac) and zstd, all built from the submodule, so the three platforms decode with the same code.
# Every hunk's CRC is checked (VERIFY_BLOCK_CRC): a damaged hunk is an error, never a sector of zeros. LZMA's assembly
# decoder is left out: it exists only for x64 Windows and arm64 Linux, and the C decoder gives the same bytes.
set(CHDR_VERIFY_BLOCK_CRC ON CACHE BOOL "" FORCE)
set(CHDR_WANT_RAW_DATA_SECTOR ON CACHE BOOL "" FORCE)
set(WITH_SYSTEM_ZLIB OFF CACHE BOOL "" FORCE)
set(WITH_SYSTEM_ZSTD OFF CACHE BOOL "" FORCE)
set(WITH_LZMA_ASM OFF CACHE BOOL "" FORCE)
# The debugger's history (#6) keeps its save states deflated by the same miniz: its compressing half too, which
# libchdr leaves out (it only inflates). Its decoder is the same code either way.
set(MINIZ_DEFLATE_APIS ON CACHE BOOL "" FORCE)
add_subdirectory(third_party/libchdr EXCLUDE_FROM_ALL)
if(MSVC)
	target_compile_options(chdr-static PRIVATE /W3)   # third-party code: not held to the emulator's /W4
endif()
target_link_libraries(chevoz_machine PRIVATE chdr-static miniz)
# miniz's target names no include folder of its own: libchdr adds it to its own sources.
target_include_directories(chevoz_machine PRIVATE third_party/libchdr/deps/miniz-3.1.1)

# satdsp's disassembler (cheviman/saturn-fullset#49), from saturn-fullset's tools/ as it is, as satdisc's image
# builder: the headless shows the SCU DSP's program in its dumps and its trace in the words its author wrote it in.
set(SATDSP_DIR ${FULLSET_COPIES}/tools/dsp)
add_library(satdsp_dis STATIC ${SATDSP_DIR}/dsp_dis.c)
set_target_properties(satdsp_dis PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
target_include_directories(satdsp_dis PUBLIC ${SATDSP_DIR})
if(MSVC)
	target_compile_definitions(satdsp_dis PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()

add_executable(chevoz_headless src/headless/headless.cpp src/headless/frame_io.cpp src/headless/replay.cpp src/headless/smem_io.cpp src/headless/sci_out.cpp src/headless/mednafen_debug.cpp src/headless/zones_out.cpp src/headless/heaps_out.cpp src/headless/cpu_counts.cpp src/headless/vdp2_reads.cpp src/headless/scsp_keys.cpp src/headless/scu_dsp_out.cpp src/headless/mcp.cpp src/headless/mcp_heaps.cpp src/headless/comms_link.cpp src/headless/alerts_run.cpp)
target_link_libraries(chevoz_headless PRIVATE chevoz_machine satdsp_dis)
# --mcp reads its messages on a thread of its own (#7).
find_package(Threads REQUIRED)
target_link_libraries(chevoz_headless PRIVATE Threads::Threads)
# chevoz_headless.sources beside it (cheviman/saturn-fullset#748): every file it was compiled from, with its SHA-256
# (tools/cmake/sources_stamp.cmake). The SDK's frame checks run whichever headless emulator.ini names, often one another
# worktree built: an older one failed clocks.py 6 of 28 with nothing saying it was older. framecheck.py checks the
# stamp against its tree's emu/ and says which files differ. Its paths start at chevoz's root (#300): every file the
# headless is built from is chevoz's, the copies from saturn-fullset included.
include(${FULLSET_COPIES}/tools/cmake/sources_stamp.cmake)
saturn_sources_stamp(chevoz_headless.sources ROOT "${CMAKE_CURRENT_SOURCE_DIR}" TARGETS chevoz_headless)

enable_testing()

# The debugging core (#7): a run observed at every frame (every region read, the registers, the screenshot) gives
# the same machine as a run nobody looks at; one written byte, the control, doesn't.
add_executable(test_debug_observe tests/debug/observe.cpp)
target_link_libraries(test_debug_observe PRIVATE chevoz_machine)
add_test(NAME debug_observe COMMAND test_debug_observe ${CMAKE_CURRENT_BINARY_DIR}/debug-observe-test)
# The heap reader (#263) on a synthetic boot ROM, with no SDK: figures and callers against the blocks laid out, and
# the run with the reader is the run without it.
add_executable(test_debug_heaps tests/debug/heaps.cpp)
target_link_libraries(test_debug_heaps PRIVATE chevoz_machine)
target_include_directories(test_debug_heaps PRIVATE ${FULLSET_COPIES}/sdk/janus/libjanus/kernel/mm)
add_test(NAME debug_heaps COMMAND test_debug_heaps ${CMAKE_CURRENT_BINARY_DIR}/debug-heaps-test)
# The reads the core used to refuse (#166): on-chip, cache arrays, the CD block, the registers made at the read.
add_executable(test_debug_peek tests/debug/peek.cpp)
target_link_libraries(test_debug_peek PRIVATE chevoz_machine)
add_test(NAME debug_peek COMMAND test_debug_peek ${CMAKE_CURRENT_BINARY_DIR}/debug-peek-test)

# The video viewers (#262): a list and a VDP2 setup whose answers come from the manuals, each table's dots exactly its
# command's, the cycle patterns as written (and A1/B1 ignored when not split, the control), and a run that called every
# viewer at every frame equal to one that didn't.
add_executable(test_debug_video tests/debug/video.cpp)
target_link_libraries(test_debug_video PRIVATE chevoz_machine)
add_test(NAME debug_video COMMAND test_debug_video ${CMAKE_CURRENT_BINARY_DIR}/debug-video-test)

add_executable(test_debug_program tests/debug/program.cpp)
target_link_libraries(test_debug_program PRIVATE chevoz_machine)
add_test(NAME debug_program COMMAND test_debug_program ${CMAKE_CURRENT_BINARY_DIR}/debug-program-test)

# The SH-2 against htmlsaturn's oracle (the reference pseudocode, exported to a case file).
add_executable(test_sh2_oracle tests/sh2/oracle.cpp)
target_link_libraries(test_sh2_oracle PRIVATE chevoz_core)
add_test(NAME sh2_oracle COMMAND test_sh2_oracle ${CMAKE_CURRENT_SOURCE_DIR}/tests/sh2/oracle-cases.txt)

# The SH-2's SCI transmitter (#31): each character at the cycle the SH7604 manual's bit-rate formula gives,
# worked out in the test from the manual and not read back from the emulator. Needs no exported file.
add_executable(test_sh2_sci tests/sh2/sci.cpp)
target_link_libraries(test_sh2_sci PRIVATE chevoz_core)
add_test(NAME sh2_sci COMMAND test_sh2_sci)
# The SCI's receiver (#348): characters on RxD, each cycle and flag from the manual's section 13.
add_executable(test_sh2_sci_rx tests/sh2/sci_rx.cpp)
target_link_libraries(test_sh2_sci_rx PRIVATE chevoz_core)
add_test(NAME sh2_sci_rx COMMAND test_sh2_sci_rx)

# chevoz_headless --sci-until's rule (cheviman/saturn-fullset#621): the line a CPU's characters must hold to stop the run, fed bytes alone.
add_executable(test_headless_sci_until tests/headless/sci_until.cpp src/headless/sci_out.cpp src/machine/host_text.cpp)
target_include_directories(test_headless_sci_until PRIVATE src)
target_link_libraries(test_headless_sci_until PRIVATE chevoz_core)
add_test(NAME headless_sci_until COMMAND test_headless_sci_until)

# chevoz_headless --record and --replay (#261): what the SMPC hands for a port against ST-169-R1's tables, a recording
# written around a frame's input and read back, replayed to the same bytes every frame; its controls, a step one
# frame late and a recording whose bytes are not the SMPC's, must fail. Needs no disc and no BIOS.
add_executable(test_headless_replay tests/headless/replay.cpp src/headless/replay.cpp src/headless/frame_io.cpp)
target_include_directories(test_headless_replay PRIVATE src)
target_link_libraries(test_headless_replay PRIVATE chevoz_machine)
add_test(NAME headless_replay COMMAND test_headless_replay ${CMAKE_CURRENT_BINARY_DIR})

# The SH-2's idle skip against its timers (#37): runDry stops one cycle before the FRT's and the WDT's
# next event, a whole turn away when the counter already sits on one. Needs no exported file.
add_executable(test_sh2_rundry_timers tests/sh2/rundry_timers.cpp)
target_link_libraries(test_sh2_rundry_timers PRIVATE chevoz_core)
add_test(NAME sh2_rundry_timers COMMAND test_sh2_rundry_timers)
# A wait that counts its looks, as Janus's slave waits (#372): run whole and taken in one go, the CPU is the same after
# every segment. Needs no exported file.
add_executable(test_sh2_counted_wait tests/sh2/counted_wait.cpp)
target_link_libraries(test_sh2_counted_wait PRIVATE chevoz_core)
add_test(NAME sh2_counted_wait COMMAND test_sh2_counted_wait)

# The SH-2 bus state controller's refresh timer (#77): RTCNT at RTCSR's clock, CMF and RTCNT back to 0 on the
# match with RTCOR, the CMI request while CMF and CMIE are 1 and the H'A55A write key, worked out in the test
# from the SH7604 hardware manual's section 7. Needs no exported file.
add_executable(test_sh2_refresh tests/sh2/refresh.cpp)
target_link_libraries(test_sh2_refresh PRIVATE chevoz_core)
add_test(NAME sh2_refresh COMMAND test_sh2_refresh)

# The SH-2 FRT's status flags (cheviman/saturn-fullset#327): each is cleared by a 0 only after it was read as 1, so one raised between a
# program's read and its write of FTCSR stays, from the SH7604 hardware manual's 11.2.5. Needs no exported file.
add_executable(test_sh2_ftcsr tests/sh2/ftcsr.cpp)
target_link_libraries(test_sh2_ftcsr PRIVATE chevoz_core)
add_test(NAME sh2_ftcsr COMMAND test_sh2_ftcsr)

# The SH-2 FRT's TEMP (#120): FRC, OCRA/OCRB and FICR go through one 8-bit register, so FRC's two byte reads are one
# count across a carry of its lower byte, from the SH7604 hardware manual's 11.3. Needs no exported file.
add_executable(test_sh2_frt_temp tests/sh2/frt_temp.cpp)
target_link_libraries(test_sh2_frt_temp PRIVATE chevoz_core)
add_test(NAME sh2_frt_temp COMMAND test_sh2_frt_temp)

# The SH-2's other status flags (#140): SSR's, WTCSR's OVF, RSTCSR's WOVF, CHCR's TE and DMAOR's AE and NMIF are each
# cleared by a 0 only after they were read as 1, and FTCSR's rule holds for a word written at H'FE10, from the SH7604
# hardware manual's 9.2, 12.2 and 13.2.7. Needs no exported file.
add_executable(test_sh2_status_flags tests/sh2/status_flags.cpp)
target_link_libraries(test_sh2_status_flags PRIVATE chevoz_core)
add_test(NAME sh2_status_flags COMMAND test_sh2_status_flags)

# The SH-2's on-chip interrupt requests (#94): each a level held while its flag and enable bit are 1, so a handler
# that returns without clearing the flag is taken again and a flag or enable cleared before service withdraws it, and
# within a level table 5.4's order, from the SH7604 hardware manual's 5.2.5 and table 5.4. Needs no exported file.
add_executable(test_sh2_irq_level tests/sh2/irq_level.cpp)
target_link_libraries(test_sh2_irq_level PRIVATE chevoz_core)
add_test(NAME sh2_irq_level COMMAND test_sh2_irq_level)
# What accepting an interrupt or the NMI costs (#310), table 5.8.
add_executable(test_sh2_irq_cost tests/sh2/irq_cost.cpp)
target_link_libraries(test_sh2_irq_cost PRIVATE chevoz_core)
add_test(NAME sh2_irq_cost COMMAND test_sh2_irq_cost)

# The SH-2 division unit's overflow (#205): a quotient outside signed 32 bits overflows, the minus side down to -2^32
# included, and so does a division of two negative numbers whose quotient is the maximum value with a remainder, from
# the SH7604 hardware manual's 10.3.3 and table 10.2. Needs no exported file.
add_executable(test_sh2_divu tests/sh2/divu.cpp)
target_link_libraries(test_sh2_divu PRIVATE chevoz_core)
add_test(NAME sh2_divu COMMAND test_sh2_divu)

# The SH-2's exceptions of a program's error (#16): address errors (vectors 9 and 10) and undefined code
# (vectors 4 and 6), with the vector, the stacked SR and PC and R15 written from the SH7604 hardware
# manual's section 4; every one of the 65,536 codes against the manual's instruction codes. Needs no
# exported file.
add_executable(test_sh2_exceptions tests/sh2/exceptions.cpp)
target_link_libraries(test_sh2_exceptions PRIVATE chevoz_core)
add_test(NAME sh2_exceptions COMMAND test_sh2_exceptions)

# A longword write that takes a CPU address error (cheviman/saturn-fullset#364): where it lands in high work RAM and in sound RAM, on the
# B-bus, and how many instructions complete after it, alone, in a delay slot and before a second write, against the
# console's photo of sdk/tests/sh2_write_error, with the rule before cheviman/saturn-fullset#364 as the control. Needs no exported file.
add_executable(test_sh2_write_error tests/sh2/write_error.cpp)
target_link_libraries(test_sh2_write_error PRIVATE chevoz_core)
add_test(NAME sh2_write_error COMMAND test_sh2_write_error)

# The SH-2's user break controller (#67): the examples of the SH7604 hardware manual's 6.3.6 with their
# register values as printed, table 6.3's address bits, the break held pending at mask 15, the DMAC's cycles,
# the reserved bits and the mode compatible with the SH7000 series; the PC stacked is 6.3.5's. Needs no
# exported file.
add_executable(test_sh2_ubc tests/sh2/ubc.cpp)
target_link_libraries(test_sh2_ubc PRIVATE chevoz_core)
add_test(NAME sh2_ubc COMMAND test_sh2_ubc)

# The SH-2's cache holds data (#22): the stale read across two CPUs, OD, TW, the LRU, TAS.B and CCR's landing.
add_executable(test_sh2_cache tests/sh2/cache.cpp)
target_link_libraries(test_sh2_cache PRIVATE chevoz_core)
add_test(NAME sh2_cache COMMAND test_sh2_cache)

# No interrupt is accepted right after LDC, STC, LDS or STS (#149): each kind of request on that boundary, beside its
# control after an ordinary instruction. Needs no exported file.
add_executable(test_sh2_irq_hold tests/sh2/irq_hold.cpp)
target_link_libraries(test_sh2_irq_hold PRIVATE chevoz_core)
add_test(NAME sh2_irq_hold COMMAND test_sh2_irq_hold)

# The SH-2's counters (#229, #292): loops whose states the SH7604 manual's tables give, counted by PC, a loop one NOP
# longer as the control, a loop whose fetches miss the four ways by construction, and a run counted against one not
# counted. Needs no exported file.
add_executable(test_sh2_counts tests/sh2/counts.cpp)
target_link_libraries(test_sh2_counts PRIVATE chevoz_core)
add_test(NAME sh2_counts COMMAND test_sh2_counts)

# The SH-2's fetch page shortcut on the system bus (#79): SystemBus sets Bus::pages each time it builds its page
# table, so a fetch of code in work RAM with the cache off skips the bus's readWord, and it costs the same cycles as
# through it. Needs no exported file.
add_executable(test_sh2_fetch_pages tests/sh2/fetch_pages.cpp)
target_link_libraries(test_sh2_fetch_pages PRIVATE chevoz_core)
add_test(NAME sh2_fetch_pages COMMAND test_sh2_fetch_pages)

# What an access costs the SH-2 in each memory (#189): a measuring disc's loops against its page on the console, high and
# low work RAM, the 4 MB RAM cartridge and the VRAMs, through the cache and past it, and the table before as the control.
add_executable(test_sh2_memory_costs tests/sh2/memory_costs.cpp)
target_link_libraries(test_sh2_memory_costs PRIVATE chevoz_core)
add_test(NAME sh2_memory_costs COMMAND test_sh2_memory_costs)

# The SH-2 against htmlsaturn's SH-2 on every opcode. The case file is generated (48 MB, not in the
# repo): node tests/sh2/export-differential.mjs <htmlsaturn> build/sh2-differential.txt
add_executable(test_sh2_differential tests/sh2/differential.cpp)
target_link_libraries(test_sh2_differential PRIVATE chevoz_core)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/sh2-differential.txt)
	add_test(NAME sh2_differential COMMAND test_sh2_differential ${CMAKE_CURRENT_BINARY_DIR}/sh2-differential.txt)
endif()

# The 68000 against htmlsaturn's EstyJs core on every opcode. The case file is generated (not in the
# repo): node tests/m68k/export-differential.mjs <htmlsaturn> build/m68k-differential.txt
add_executable(test_m68k_differential tests/m68k/differential.cpp)
target_link_libraries(test_m68k_differential PRIVATE chevoz_core)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/m68k-differential.txt)
	add_test(NAME m68k_differential COMMAND test_m68k_differential ${CMAKE_CURRENT_BINARY_DIR}/m68k-differential.txt)
endif()

# The SCSP DSP's float conversions against htmlsaturn's. The case file is generated (not in the
# repo): node tests/scsp/export-dspfloat.mjs <htmlsaturn> build/scsp-dspfloat.txt
add_executable(test_scsp_dspfloat tests/scsp/dspfloat.cpp)
target_link_libraries(test_scsp_dspfloat PRIVATE chevoz_core)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/scsp-dspfloat.txt)
	add_test(NAME scsp_dspfloat COMMAND test_scsp_dspfloat ${CMAKE_CURRENT_BINARY_DIR}/scsp-dspfloat.txt)
endif()

# The SCSP's envelope against the console's measured times (cheviman/saturn-fullset#202): the attack's curve and length, the decays' and
# the release's step, the key rate scale.
add_executable(test_scsp_envelope tests/scsp/envelope.cpp)
target_link_libraries(test_scsp_envelope PRIVATE chevoz_core)
add_test(NAME scsp_envelope COMMAND test_scsp_envelope)

# The SCSP's slots against ST-077-R2 (#100), each case naming its page: EGHOLD, LPSLNK and the key rate scale on
# every rate; the LFO's waves, depths, rates, reset and noise; FM's sources and shift; the data sources; TL and the
# mixer's levels and pans.
add_executable(test_scsp_slots tests/scsp/slots.cpp)
target_link_libraries(test_scsp_slots PRIVATE chevoz_core)
add_test(NAME scsp_slots COMMAND test_scsp_slots)

# The SCSP's timers, interrupts and MIDI flags against ST-077-R2 (#100), through the bus.
add_executable(test_scsp_timers tests/scsp/timers.cpp)
target_link_libraries(test_scsp_timers PRIVATE chevoz_core)
add_test(NAME scsp_timers COMMAND test_scsp_timers)
# The sound side on its own clock (#195): the chip's sample n at the 68000's cycle 256 n, however the SH-2's side cuts
# the time; the 68000 the same byte for byte under every cut, the rule before #195 as the control.
add_executable(test_scsp_sound_clock tests/scsp/sound_clock.cpp)
target_link_libraries(test_scsp_sound_clock PRIVATE chevoz_core)
add_test(NAME scsp_sound_clock COMMAND test_scsp_sound_clock)
# The SCSP's write-only bits read 0 (#114, ST-077-R2 p. 35): each one written and read back through the 68000's and
# the SH-2's reads; the readable bits beside them are the control.
add_executable(test_scsp_readback tests/scsp/readback.cpp)
target_link_libraries(test_scsp_readback PRIVATE chevoz_core)
add_test(NAME scsp_readback COMMAND test_scsp_readback)

# VDP2 8x8 and 16x16 cells, flipped and not, on NBG0 and RBG0, against htmlsaturn's frame (#11). The case
# file is generated (not in the repo): node tests/vdp2/export-cells.mjs <htmlsaturn> build/vdp2-cells.txt
# The VDP2's cycle patterns and ZMCTL (#25): scenes whose answers come from ST-058-R2's tables, no case file.
# Built with -DVDP2_CYCLES_FRAMES_ONLY against the core before #25 it checks only the frames, and fails: the control.
add_executable(test_vdp2_cycles tests/vdp2/cycles.cpp)
target_link_libraries(test_vdp2_cycles PRIVATE chevoz_core)
add_test(NAME vdp2_cycles COMMAND test_vdp2_cycles)
add_executable(test_vdp2_cells tests/vdp2/cells.cpp)
target_link_libraries(test_vdp2_cells PRIVATE chevoz_core)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/vdp2-cells.txt)
	add_test(NAME vdp2_cells COMMAND test_vdp2_cells ${CMAKE_CURRENT_BINARY_DIR}/vdp2-cells.txt)
endif()

# VDP2 rotation against the manual's rules, with no case file (#26): screen-over 1 draws OVPNRA outside the
# plane, a table changed between lines moves the lines below when RPRCTL reads Xst again, and a 2-word
# coefficient's line colour data colours each line; each with its control. Each parameter's own plane size (#379) and,
# in double-density interlace, each field's own tables (#360).
add_executable(test_vdp2_rotation tests/vdp2/rotation.cpp)
target_link_libraries(test_vdp2_rotation PRIVATE chevoz_core)
add_test(NAME vdp2_rotation COMMAND test_vdp2_rotation)

# The VDP2's window and color offset rules against frames worked out by hand from ST-058-R2 (#27): the
# sprite window, the color offset after color calculation, and the normal window the chip invalidates.
add_executable(test_vdp2_window_offset tests/vdp2/window_offset.cpp)
target_link_libraries(test_vdp2_window_offset PRIVATE chevoz_core)
add_test(NAME vdp2_window_offset COMMAND test_vdp2_window_offset)

# The sprite layer against frames worked out by hand from ST-058-R2: its color offset after its color calculation
# (#39), its window, WCTLC's upper byte (#41), and its color calculation by CCCTL's CCMD and CCRTMD with the line
# color screen under it (#49). Built with -DSPRITE_LAYER_BEFORE_157_159 or -DSPRITE_LAYER_BEFORE_168 against the core
# before them it fails the feature scenes and passes the controls.
add_executable(test_vdp2_sprite_layer tests/vdp2/sprite_layer.cpp)
target_link_libraries(test_vdp2_sprite_layer PRIVATE chevoz_core)
add_test(NAME vdp2_sprite_layer COMMAND test_vdp2_sprite_layer)

# The back screen and line color screen tables read for the height the frame is drawn at (#51): TVMD's vertical
# resolution changed between two frames, the second frame's lines past the old height against the tables' entries
# for them, worked out by hand from ST-058-R2 (Figures 7.2 and 7.4, pp.173-175).
add_executable(test_vdp2_line_tables tests/vdp2/line_tables.cpp)
target_link_libraries(test_vdp2_line_tables PRIVATE chevoz_core)
add_test(NAME vdp2_line_tables COMMAND test_vdp2_line_tables)
# The VDP2's registers written during the display (#339): an SH-2 program writes five of them from the SCU's timer 0,
# and the frame splits on that line; the controls and the composing thread. In double-density interlace, each field's
# lines with that field's registers (#360).
add_executable(test_vdp2_line_registers tests/vdp2/line_registers.cpp)
target_link_libraries(test_vdp2_line_registers PRIVATE chevoz_machine)
add_test(NAME vdp2_line_registers COMMAND test_vdp2_line_registers)
# The VDP2 memory each display line had (#359): an SH-2 program writes VRAM, colour RAM, the line scroll and the
# coefficient tables from the SCU's timer 0, and the lines above keep the old values.
add_executable(test_vdp2_beam_memory tests/vdp2/beam_memory.cpp)
target_link_libraries(test_vdp2_beam_memory PRIVATE chevoz_machine)
add_test(NAME vdp2_beam_memory COMMAND test_vdp2_beam_memory)
# And as a run shows it: a boot ROM of the same picture through --png and --frame-hashes (#339).
add_test(NAME vdp2_line_registers_run COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/vdp2/line_registers.py
	$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/vdp2_line_registers_run)

# chevoz's game library (#90): discs made by the test, their IP.BIN read through machine::peekDisc, the cache that
# keeps a second start from opening any disc, and the state kept per game. No window: library.cpp needs no SDL.
add_executable(test_app_library tests/app/library.cpp src/app/library.cpp)
target_link_libraries(test_app_library PRIVATE chevoz_machine)
add_test(NAME app_library COMMAND test_app_library ${CMAKE_CURRENT_BINARY_DIR}/library-test)

# #356: discs beside and named with characters no code page has, by the loader and the peek.
add_executable(test_disc_names tests/machine/disc_names.cpp)
target_link_libraries(test_disc_names PRIVATE chevoz_machine)
add_test(NAME disc_names COMMAND test_disc_names ${CMAKE_CURRENT_BINARY_DIR}/disc-names-test
	${CMAKE_CURRENT_SOURCE_DIR}/tests/cd/chd_fixture.chd)

# The VDP2's composition against frames worked out by hand from ST-058-R2 (#97): bitmaps of NBG0 and NBG1, NBG2
# and NBG3, priority numbers and special priority, color calculation between the top and second images only, its
# add and ratio modes, line color insertion, the extended and the special color calculation, the transparent code
# and its disable bit, normal shadow and the back screen; the sprite as one of the images (#117); each case names
# its page. Built with -DCOMPOSE_BEFORE_294 against the core before #117 it fails the #117 scenes.
add_executable(test_vdp2_compose tests/vdp2/compose.cpp)
target_link_libraries(test_vdp2_compose PRIVATE chevoz_core)
add_test(NAME vdp2_compose COMMAND test_vdp2_compose)
# The frame with the display off (#86): TVMD DISP 0 gives the frame TVMD's other bits size, all of it the blanking's
# colour with no screen or sprite, under BDCLMD 0 and 1; the control is the same scene with DISP 1.
add_executable(test_vdp2_display_off tests/vdp2/display_off.cpp)
target_link_libraries(test_vdp2_display_off PRIVATE chevoz_core)
add_test(NAME vdp2_display_off COMMAND test_vdp2_display_off)
# VCNT counts from the display's first line (#139): 0 there and the display's line count on the V blank's first, in
# each VRESO, on NTSC and PAL, and in double-density interlace. The control is the count from VBlank-IN.
add_executable(test_vdp2_vcounter tests/vdp2/vcounter.cpp)
target_link_libraries(test_vdp2_vcounter PRIVATE chevoz_core)
add_test(NAME vdp2_vcounter COMMAND test_vdp2_vcounter)
add_executable(test_vdp2_hcounter tests/vdp2/hcounter.cpp)
target_link_libraries(test_vdp2_hcounter PRIVATE chevoz_core)
add_test(NAME vdp2_hcounter COMMAND test_vdp2_hcounter)
# The composition on its own thread (#162): the frame it hands over is composeOn()'s of the state submit() copied,
# writes made after submit() never reach it, and the control, the same write made before, changes the hash.
add_executable(test_vdp2_compose_thread tests/vdp2/compose_thread.cpp)
target_link_libraries(test_vdp2_compose_thread PRIVATE chevoz_machine)
add_test(NAME vdp2_compose_thread COMMAND test_vdp2_compose_thread)
# The GPU composer's shaders in the repository are the ones of their source (#383); the control is changed copies of them.
add_test(NAME vdp2_gpu_shaders COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/vdp2_gpu/shaders.py
	${CMAKE_CURRENT_BINARY_DIR}/vdp2-gpu-shaders-test)
# The VDP2's read-only registers keep no write (#141): different writes to TVSTAT, VER, HCNT and VCNT leave the same
# register bank (what --dump writes), and reads of any size give the status; the control is a writable register.
add_executable(test_vdp2_read_only_regs tests/vdp2/read_only_regs.cpp)
target_link_libraries(test_vdp2_read_only_regs PRIVATE chevoz_core)
add_test(NAME vdp2_read_only_regs COMMAND test_vdp2_read_only_regs)

# The VDP1's high-speed shrink against ST-013-R3 (#28) and the dots a scaled sprite shows without it (#47):
# scaled and distorted sprites, reduced and enlarged, HSS on and off, show the columns hss.py works out from the
# manual's Figure 6.5, after checking its rules against every row of it; the rest of what HSS leaves alone is
# checked against the same sprite without it, and the last line hashes control scenes #47 doesn't change. The
# case file is generated (not in the repo): py tests/vdp1/hss.py build/vdp1-hss.txt
add_executable(test_vdp1_hss tests/vdp1/hss.cpp)
target_link_libraries(test_vdp1_hss PRIVATE chevoz_core)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/vdp1-hss.txt)
	add_test(NAME vdp1_hss COMMAND test_vdp1_hss ${CMAKE_CURRENT_BINARY_DIR}/vdp1-hss.txt)
endif()

# FBCR's EOS, DIE and DIL take effect at the frame buffer switch (ST-013-R3 p.35, #48): written between two
# commands of a frame, or after the switch, they wait for the next one; written before it, they change the next
# frame (the controls).
add_executable(test_vdp1_fbcr_latch tests/vdp1/fbcr_latch.cpp)
target_link_libraries(test_vdp1_fbcr_latch PRIVATE chevoz_core)
add_test(NAME vdp1_fbcr_latch COMMAND test_vdp1_fbcr_latch)

# The drawing commands against ST-013-R3 (#96): scenes worked out by hand from the manual, each case naming its
# page and figure, the whole draw bank compared word for word with what the manual says.
add_executable(test_vdp1_commands tests/vdp1/commands.cpp)
target_link_libraries(test_vdp1_commands PRIVATE chevoz_core)
add_test(NAME vdp1_commands COMMAND test_vdp1_commands)

# Shapes whose lines run over 999 dots inside the vertex range -1024..1023 are drawn (ST-013-R3 p.105, #30), the
# console's quad of cheviman/saturn-fullset#145 among them; the 999-dot shapes are the control.
add_executable(test_vdp1_long_shapes tests/vdp1/long_shapes.cpp)
target_link_libraries(test_vdp1_long_shapes PRIVATE chevoz_core)
add_test(NAME vdp1_long_shapes COMMAND test_vdp1_long_shapes)

# A palette sprite keeps color RAM mode 2's 8 bits a channel, alone and through color calculation (ST-058-R2 p.42,
# #121); the mode 0 case is the control.
# The VDP1's drawing takes its list's time (#146): an SH-2 program starts it with PTMR and counts to its draw end;
# longer lists end later, one longer than a field is cut by the change or, with none, ends in the next field.
add_executable(test_vdp1_draw_time tests/vdp1/draw_time.cpp)
target_link_libraries(test_vdp1_draw_time PRIVATE chevoz_machine)
add_test(NAME vdp1_draw_time COMMAND test_vdp1_draw_time)
# When the VDP1 changes its frame buffers (#212): FCT written on lines of the blank and of the display, against the
# console's answer, the change at V-Blank-OUT's line; and the DIL that V-Blank-OUT took.
add_executable(test_vdp1_change_time tests/vdp1/change_time.cpp)
target_link_libraries(test_vdp1_change_time PRIVATE chevoz_machine)
add_test(NAME vdp1_change_time COMMAND test_vdp1_change_time)
# The VDP1 reads no table while an SCU DMA's burst writes its VRAM (ST-013-R3, "access", p. vi): a list started
# inside its own DMA, linked out of order, is the new one; the CPU's single writes are the control.
add_executable(test_vdp1_dma_fetch tests/vdp1/dma_fetch.cpp)
target_link_libraries(test_vdp1_dma_fetch PRIVATE chevoz_machine)
add_test(NAME vdp1_dma_fetch COMMAND test_vdp1_dma_fetch)

# The manual erase and change against ST-013-R3 4.2, pp. 38-39 (#161): the erase is the display bank's, in the field
# after V-Blank-OUT takes it, and the bank drawn keeps what the CPU wrote; the native before #161 is the control.
add_executable(test_vdp1_manual_erase tests/vdp1/manual_erase.cpp)
target_link_libraries(test_vdp1_manual_erase PRIVATE chevoz_machine)
add_test(NAME vdp1_manual_erase COMMAND test_vdp1_manual_erase)

# The erase in the V blank against the console (#315): it reaches the dots the blank has time for, row by
# row from the area's top; the 1-cycle mode's erase, made during the display, the whole area.
add_executable(test_vdp1_vblank_erase tests/vdp1/vblank_erase.cpp)
target_link_libraries(test_vdp1_vblank_erase PRIVATE chevoz_machine)
add_test(NAME vdp1_vblank_erase COMMAND test_vdp1_vblank_erase)

# Where in the V blank VBE is looked at (#329): an SH-2 program writes it at places along the blank's first lines, and
# only what TVMR holds at the first H-Blank-IN after V-Blank-IN erases; Street Fighter Alpha's sequence erases too.
add_executable(test_vdp1_vbe_time tests/vdp1/vbe_time.cpp)
target_link_libraries(test_vdp1_vbe_time PRIVATE chevoz_machine)
add_test(NAME vdp1_vbe_time COMMAND test_vdp1_vbe_time)

add_executable(test_vdp1_cram_mode2 tests/vdp1/cram_mode2.cpp)
target_link_libraries(test_vdp1_cram_mode2 PRIVATE chevoz_core)
add_test(NAME vdp1_cram_mode2 COMMAND test_vdp1_cram_mode2)

# The CD reader's directory listing against htmlsaturn's (#14): files of size 0 in the root and in a
# subdirectory stay listed. The image and its listing are generated (not in the repo):
# node tests/cd/export-listing.mjs <htmlsaturn> build/cd-listing.txt
add_executable(test_cd_listing tests/cd/listing.cpp)
target_link_libraries(test_cd_listing PRIVATE chevoz_core)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/cd-listing.txt)
	add_test(NAME cd_listing COMMAND test_cd_listing ${CMAKE_CURRENT_BINARY_DIR}/cd-listing.txt)
endif()

# A disc folder's virtual disc against satdisc's image of it (#15): the image built in memory and every sector the
# CD reader serves from it are the .iso satdisc writes with the same SOURCE_DATE_EPOCH. disc_folder.py makes the
# folders and runs satdisc, built here from tools/ as it is so the test needs no other build.
add_executable(test_cd_disc_folder tests/cd/disc_folder.cpp src/headless/disc_folder.cpp src/machine/host_text.cpp)
target_link_libraries(test_cd_disc_folder PRIVATE chevoz_core satdisc_iso)
target_include_directories(test_cd_disc_folder PRIVATE src)
add_executable(satdisc ${SATDISC_DIR}/satdisc.c)
target_link_libraries(satdisc PRIVATE satdisc_iso)
set_target_properties(satdisc PROPERTIES C_STANDARD 11 C_STANDARD_REQUIRED ON C_EXTENSIONS OFF)
if(MSVC)
	target_compile_definitions(satdisc PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
find_package(Python3 COMPONENTS Interpreter)
if(Python3_Interpreter_FOUND)
	# chevoz_headless --mcp driven as an MCP client drives it (#7): its RAM reads against --dump's and --trace's
	# bytes of the same frame, its screenshot against --png's file; the control must find them apart.
	add_test(NAME debug_mcp COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/mcp.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-mcp-test)
	add_test(NAME debug_mcp_control COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/mcp.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-mcp-control --control)
	# #357: the files an MCP client names stay inside the project's folder, or --files'.
	add_test(NAME debug_mcp_files COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/mcp_files.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-mcp-files-test)
	# #8: the events worth a look and a stub annotator's notes, on boot ROMs of the script's own: the waits named, the
	# loops that go on left alone, the machine the same with the annotator off, on, absent and slow.
	add_test(NAME debug_alerts COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/alerts.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-alerts-test)
	# #92: each kind of alert raised by a boot ROM of the script's own, and not by the one nearest to it.
	add_test(NAME debug_alert_kinds COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/alert_kinds.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-alert-kinds-test)
	# #6: a state saved at a frame gives, loaded into the same machine, a fresh one and held inside a frame, the frames
	# of the run that never stopped; a step back of one instruction of each processor and of one frame lands where the
	# step came from; a rewind over a scheduled button replays it. The control: a state with the scheduler's clock left
	# at a later frame's diverges. On the synthetic ROM with 120 frames; the discs' 600 are run by hand (docs/decisions.md).
	add_test(NAME debug_rewind COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/rewind.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-rewind-test --frames 120)
	# #265: run_back_to_write lands where a forward run's watchpoint on the same range stops (processor, PC, every register
	# and the memories, and the frame's state hash from there), walks back a write at a time and across frames; the
	# controls: a range nothing wrote, between frames and inside a frame held by a breakpoint, leaves the machine as it was.
	add_test(NAME debug_write_back COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/write_back.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-write-back-test)
	# #266: load_state's machine is the state file, byte for byte, and a state a frame later is another (the control). Its
	# time and the comparison with the code before it (--other, --budget-ms) are measured by hand on a loaded machine.
	add_test(NAME debug_load_state COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/load_state.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-load-state-test)
	# #34: chevoz_headless --se-live driven by a client of the test's own that speaks Saturn Explorer's live protocol (v25):
	# a run with a client polling and one stepped a frame at a time with a snapshot at each give every frame's picture and
	# state of the run without a client (whose pictures are the plain headless's); the sections are --dump's and --trace's
	# bytes; breakpoints, an instruction step, a watchpoint, a tracepoint, pokes and payloads past their ceilings keep the
	# stream in step. The control: after a poke the state parts from the run without it.
	# The run's one log (#92): a boot ROM's SCI line comes out of --log, the MCP's log and Saturn Explorer's block.
	add_test(NAME debug_log COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/log.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-log-test)
	add_test(NAME debug_se_live COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/se_live.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-se-live-test --frames 60)
	# chevoz_headless --cart-flash (#316): a boot ROM programs a sector of the Action Replay's flash, the image written
	# holds it (the even byte chip 0), a second run loads it and reads it back; the control, without the option, reads 0xFF.
	add_test(NAME cart_flash_image COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/cart/flash_image.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/cart-flash-image-test)
	# chevoz_headless --backup-keep (#358): a boot ROM adds one to a byte of each backup memory and shows it; kept images
	# give the same frames twice and stay; without the option they are written and stderr says they changed.
	add_test(NAME cart_backup_keep COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/cart/backup_keep.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/cart-backup-keep-test)
	# chevoz_headless --comms-link (#317): this test is the PC program on the Action Replay's Comms Link, over TCP on
	# 127.0.0.1, with a boot ROM that does arp_byte_xchg's accesses; the controls, nothing sent and no option, wait on
	# STATUS.
	add_test(NAME cart_comms_link COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/cart/comms_link.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/cart-comms-link-test)
	# chevoz_headless --cart netlink --modem-line (#355): this test answers the call of a boot ROM that dials it, on
	# 127.0.0.1: the carrier, the bytes, 8N1's byte rate, the lag, the interrupt and the hang up; the controls, an empty
	# slot, no line, a port nobody listens on and a state loaded with no line.
	add_test(NAME cart_netlink COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/cart/netlink.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/cart-netlink-test)
	# The NetLink's save state (#355): every mode saved and loaded goes on the same, every value the code can't have
	# saved is refused, and no loaded one keeps run() from ending; the timeout is that failure's, past the 804 s a
	# 2-core Mac of 2014 takes (35 s on the development PC).
	add_executable(test_cart_netlink_state tests/cart/netlink_state.cpp)
	target_link_libraries(test_cart_netlink_state PRIVATE chevoz_machine)
	add_test(NAME cart_netlink_state COMMAND test_cart_netlink_state ${CMAKE_CURRENT_BINARY_DIR})
	set_tests_properties(cart_netlink_state PROPERTIES TIMEOUT 1800)
	# #319: the SCSP's slots as the chip runs them, through the MCP, on a boot ROM that keys one on and off: its level
	# against the console's envelope rates and its position, segment and level against $408's. Reading at every frame
	# leaves the plain run's state.
	add_test(NAME debug_sound_slots COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/sound_slots.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-sound-slots-test)
	# #320: the CD block drive as the debugging core reads it, through the MCP, against the block's periodic reports in
	# CR1-CR4, on a boot ROM that plays a range. Reading at every frame leaves the plain run's state.
	add_test(NAME debug_cd_drive COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/cd_drive.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-cd-drive-test)
	# #321: who wrote what vram_map lists, through the MCP, on a boot ROM whose master, SCU DMA and 68000 write each
	# memory at places it knows; and the run is the plain run with the record on or off.
	add_test(NAME debug_write_record COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/write_record.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-write-record-test)
	add_test(NAME cd_disc_folder COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/cd/disc_folder.py
		$<TARGET_FILE:satdisc> $<TARGET_FILE:test_cd_disc_folder>)
	# A path that is neither a disc nor a folder (#233): chevoz_headless exits with the reason instead of mounting the
	# first .cue beside it. Controls: satdisc's disc mounts as its .cue, its .iso, its folder and its disc folder.
	add_test(NAME machine_not_a_disc COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/machine/not_a_disc.py
		$<TARGET_FILE:chevoz_headless> $<TARGET_FILE:satdisc> ${CMAKE_CURRENT_BINARY_DIR}/not-a-disc-test)
	# The copies from saturn-fullset (#300) against the tree chevoz is the emu/ of, so a change on either side fails
	# that tree's tests until the other has it. CHEVOZ_FULLSET_DIR names another tree (a clone of chevoz beside one of
	# saturn-fullset); found, by default, when the folder above is saturn-fullset and its emu/ is this one.
	# fullset_copies_check is the check's control, run on every build: the copies pass as a tree of their own, and
	# fail with a byte changed or a file missing.
	set(_fullset_parent "${CMAKE_CURRENT_SOURCE_DIR}/..")
	get_filename_component(_fullset_parent "${_fullset_parent}" ABSOLUTE)
	set(_fullset_default "")
	if(EXISTS "${_fullset_parent}/sdk/CMakeLists.txt" AND EXISTS "${_fullset_parent}/tools/cmake/sources_stamp.cmake")
		get_filename_component(_fullset_emu "${_fullset_parent}/emu" REALPATH)
		get_filename_component(_fullset_self "${CMAKE_CURRENT_SOURCE_DIR}" REALPATH)
		if(_fullset_emu STREQUAL _fullset_self)
			set(_fullset_default "${_fullset_parent}")
		endif()
	endif()
	set(CHEVOZ_FULLSET_DIR "${_fullset_default}" CACHE PATH "A saturn-fullset tree to check the copies of third_party/saturn-fullset against (#300)")
	add_test(NAME fullset_copies_check COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/fullset/copies.py
		${CMAKE_CURRENT_BINARY_DIR}/fullset-copies-test)
	if(CHEVOZ_FULLSET_DIR)
		add_test(NAME fullset_copies COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/fullset_copies.py
			check ${CHEVOZ_FULLSET_DIR})
	endif()
	# The video viewers against the SDK samples' sources (#262): needs the saturn-fullset tree, its SDK build (the
	# primitives and tiles samples and the primitives_<name> control discs) and a BIOS, none of which chevoz has.
	set(CHEVOZ_SDK_BUILD_DIR "" CACHE PATH "saturn-fullset's SDK build, with samples/ and tests/game2d/, for video_samples (#262)")
	set(CHEVOZ_TEST_BIOS "" CACHE FILEPATH "A Saturn BIOS for the tests that boot the SDK's discs (#262)")
	if(CHEVOZ_FULLSET_DIR AND CHEVOZ_SDK_BUILD_DIR AND CHEVOZ_TEST_BIOS)
		add_test(NAME debug_video_samples COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/video_samples.py
			$<TARGET_FILE:chevoz_headless> --fullset ${CHEVOZ_FULLSET_DIR} --sdk-build ${CHEVOZ_SDK_BUILD_DIR}
			--bios ${CHEVOZ_TEST_BIOS} --work ${CMAKE_CURRENT_BINARY_DIR}/debug-video-samples-test)
	endif()
	# The heap reader against the program's own mm_stats (#263): saturn-fullset's sdk/tests/heaps_probe, built, and a
	# BIOS, neither of which chevoz has.
	set(CHEVOZ_HEAPS_PROBE "" CACHE PATH "The build folder of saturn-fullset's sdk/tests/heaps_probe, for debug_heaps_probe (#263)")
	if(CHEVOZ_HEAPS_PROBE AND CHEVOZ_TEST_BIOS)
		add_test(NAME debug_heaps_probe COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/heaps_probe.py
			$<TARGET_FILE:chevoz_headless> ${CHEVOZ_HEAPS_PROBE} ${CHEVOZ_TEST_BIOS}
			${CMAKE_CURRENT_BINARY_DIR}/debug-heaps-probe-test)
		if(TARGET test_app_heaps_panel)
			add_test(NAME app_heaps_panel_probe COMMAND test_app_heaps_panel ${CMAKE_CURRENT_BINARY_DIR}
				${CHEVOZ_HEAPS_PROBE} ${CHEVOZ_TEST_BIOS})
		endif()
	endif()
endif()

# A CD CHD against the .cue/.bin it was made from (#89): chd_fixture.chd (chdman 0.205 from what chd_fixture.py
# writes) gives the bins the test works out again, and through loadCue the same tracks and every sector the
# .cue/.bin gives; a copy with a byte of its hunks broken stops with DiscError, the undamaged copy is the control.
add_executable(test_cd_chd tests/cd/chd.cpp)
target_link_libraries(test_cd_chd PRIVATE chevoz_machine)
add_test(NAME cd_chd COMMAND test_cd_chd ${CMAKE_CURRENT_SOURCE_DIR}/tests/cd/chd_fixture.chd)

# A file's record against the image (#311): CdReader::readFile reads a file whose sectors lie in the image and refuses one
# that does not, a size of 0xFFFFFFFF that wrapped its 32-bit buffer to 0 bytes among them. Given a disc image and the
# folder it was built from, it also reads every root file against the folder's (the control, by hand).
add_executable(test_cd_read_file tests/cd/read_file.cpp)
target_link_libraries(test_cd_read_file PRIVATE chevoz_core)
add_test(NAME cd_read_file COMMAND test_cd_read_file)

# The drive's second disc (#299, the headless's --drive-disc): after the program's CDOFF and CDON, Get TOC gives the
# second disc's TOC, an audio CD's; without it, the first disc's (the control), and before the CDOFF, the first's too.
add_executable(test_cd_drive_disc tests/cd/drive_disc.cpp)
target_link_libraries(test_cd_drive_disc PRIVATE chevoz_core)
add_test(NAME cd_drive_disc COMMAND test_cd_drive_disc)

# A seek of the console's drive (#284): the status and the FAD the block reports during it and the time to the first
# sector, as cd_seek and cd_play on the console, and a Play of the same start while it reads (#253). Its control is the
# ODE's one step.
add_executable(test_cd_seek tests/cd/seek.cpp)
target_link_libraries(test_cd_seek PRIVATE chevoz_core)
add_test(NAME cd_seek COMMAND test_cd_seek)

# Settings sent one after another without waiting for ESEL (#365).
add_executable(test_cd_settings tests/cd/settings.cpp)
target_link_libraries(test_cd_settings PRIVATE chevoz_core)
add_test(NAME cd_settings COMMAND test_cd_settings)

# --drive saroo (#333): the nine commands the SAROO leaves unanswered and its data rate; the control is the ODE.
add_executable(test_cd_saroo tests/cd/saroo.cpp)
target_link_libraries(test_cd_saroo PRIVATE chevoz_core)
add_test(NAME cd_saroo COMMAND test_cd_saroo)

# The CD block's CR1-CR4 are two sets of latches (#80): what the host writes is not what it reads back, and a
# periodic report the block writes between the host's CR3 and CR4 does not change the command the block takes. And
# the rows of sdk/tests/cr_latches against the console's answers (#82), open until the console has answered.
add_executable(test_cd_cr_latches tests/cd/cr_latches.cpp)
target_link_libraries(test_cd_cr_latches PRIVATE chevoz_core)
add_test(NAME cd_cr_latches COMMAND test_cd_cr_latches)

# Its control (#82): the same test built against the core before 13d6765, one set of latches, which must fail where
# one set differs from two and give what that core gave the disc. The core is an emu/ folder of that commit, outside
# this tree: git worktree add --detach <dir> 13d6765^, then -DCHEVOZ_CORE_BEFORE_1FD8DA5=<dir>/emu.
set(CHEVOZ_CORE_BEFORE_1FD8DA5 "" CACHE PATH "emu/ of the commit before 13d6765, for cd_cr_latches' control")
if(CHEVOZ_CORE_BEFORE_1FD8DA5)
	set(_before "${CHEVOZ_CORE_BEFORE_1FD8DA5}/src")
	add_library(chevoz_core_before_1fd8da5 STATIC
		${_before}/sh2/sh2.cpp
		${_before}/scheduler/scheduler.cpp
		${_before}/scu/scu.cpp
		${_before}/vdp1/vdp1.cpp
		${_before}/vdp2/vdp2.cpp
		${_before}/scsp/scsp.cpp
		${_before}/cd/cd.cpp
		${_before}/cart/cart.cpp
		${_before}/m68k/m68k.cpp
		${_before}/m68k_core/m68k_core.cpp
		${_before}/system_bus/system_bus.cpp
	)
	target_include_directories(chevoz_core_before_1fd8da5 PUBLIC ${_before})
	add_executable(test_cd_cr_latches_control tests/cd/cr_latches.cpp)
	target_compile_definitions(test_cd_cr_latches_control PRIVATE CR_LATCHES_CONTROL=1)
	target_link_libraries(test_cd_cr_latches_control PRIVATE chevoz_core_before_1fd8da5)
	add_test(NAME cd_cr_latches_control COMMAND test_cd_cr_latches_control)
endif()

# The CD block's SH-1 board's tests (#178): hand-encoded SH-1 programs, no firmware ROM. The library is above, with
# the core.
set(CDBLOCK_TESTS_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/cdblock/tests/emulator)
add_executable(test_cdblock_board
	${CDBLOCK_TESTS_DIR}/main.cpp
	${CDBLOCK_TESTS_DIR}/api.cpp
	${CDBLOCK_TESTS_DIR}/board.cpp
	${CDBLOCK_TESTS_DIR}/cpu.cpp
	${CDBLOCK_TESTS_DIR}/cycles.cpp
	${CDBLOCK_TESTS_DIR}/drive.cpp
	${CDBLOCK_TESTS_DIR}/exceptions.cpp
	${CDBLOCK_TESTS_DIR}/interrupts.cpp
	${CDBLOCK_TESTS_DIR}/serial.cpp
	${CDBLOCK_TESTS_DIR}/sh7034.cpp
	${CDBLOCK_TESTS_DIR}/state.cpp
	${CDBLOCK_TESTS_DIR}/timing.cpp
)
target_compile_features(test_cdblock_board PRIVATE cxx_std_20)
set_target_properties(test_cdblock_board PROPERTIES CXX_EXTENSIONS OFF)
if(MSVC)
	target_compile_options(test_cdblock_board PRIVATE /W3)
	target_compile_definitions(test_cdblock_board PRIVATE _CRT_SECURE_NO_WARNINGS)
endif()
target_link_libraries(test_cdblock_board PRIVATE cdblock)
add_test(NAME cdblock_board COMMAND test_cdblock_board)

# The SH-1-only check (#178): sh1_only.s, assembled for the SH-1 alone (-isa=sh), runs on the board, and the
# SH-2-only MUL.L and DT are illegal instructions there; and the assembler refuses those two under -isa=sh and takes
# them under -isa=sh2 (its control), which is how an SH-1 firmware image is checked (docs/decisions.md, #5). Needs the
# sh2eb-elf binutils, looked for as the SDK's toolchain file does (SATURN_TOOLCHAIN, then ~/.local/x-tools/sh2eb-elf):
# without them the two tests are not registered, and configure says so.
if(NOT SATURN_TOOLCHAIN)
	if(DEFINED ENV{SATURN_TOOLCHAIN})
		set(SATURN_TOOLCHAIN "$ENV{SATURN_TOOLCHAIN}")
	elseif(DEFINED ENV{HOME})
		set(SATURN_TOOLCHAIN "$ENV{HOME}/.local/x-tools/sh2eb-elf")
	else()
		set(SATURN_TOOLCHAIN "$ENV{USERPROFILE}/.local/x-tools/sh2eb-elf")
	endif()
endif()
file(TO_CMAKE_PATH "${SATURN_TOOLCHAIN}" SATURN_TOOLCHAIN)
find_program(CHEVOZ_SH_AS sh2eb-elf-as HINTS ${SATURN_TOOLCHAIN}/bin NO_DEFAULT_PATH)
find_program(CHEVOZ_SH_LD sh2eb-elf-ld HINTS ${SATURN_TOOLCHAIN}/bin NO_DEFAULT_PATH)
find_program(CHEVOZ_SH_OBJCOPY sh2eb-elf-objcopy HINTS ${SATURN_TOOLCHAIN}/bin NO_DEFAULT_PATH)
# The SH-2 disassembler (#92): its listing's notes, and every word against as and objdump.
find_program(CHEVOZ_SH_OBJDUMP sh2eb-elf-objdump HINTS ${SATURN_TOOLCHAIN}/bin NO_DEFAULT_PATH)
add_executable(test_sh2_disasm tests/debug/sh2_disasm.cpp)
target_link_libraries(test_sh2_disasm PRIVATE chevoz_machine)
add_test(NAME debug_sh2_listing COMMAND test_sh2_disasm)
if(Python3_Interpreter_FOUND AND CHEVOZ_SH_AS AND CHEVOZ_SH_OBJCOPY AND CHEVOZ_SH_OBJDUMP)
	add_test(NAME debug_sh2_disasm COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/sh2_disasm.py
		$<TARGET_FILE:test_sh2_disasm> ${CHEVOZ_SH_AS} ${CHEVOZ_SH_OBJCOPY} ${CHEVOZ_SH_OBJDUMP}
		${CMAKE_CURRENT_BINARY_DIR}/sh2-disasm-test)
endif()
add_executable(test_cdblock_sh1_only tests/cdblock/sh1_only.cpp)
target_link_libraries(test_cdblock_sh1_only PRIVATE cdblock)
if(CHEVOZ_SH_AS AND CHEVOZ_SH_LD AND CHEVOZ_SH_OBJCOPY)
	set(_sh1 ${CMAKE_CURRENT_BINARY_DIR}/sh1_only)
	# Only .text is the image: the linker's default script adds a .stack section at 0x3fffff00.
	add_custom_command(OUTPUT ${_sh1}.bin
		COMMAND ${CHEVOZ_SH_AS} -isa=sh -o ${_sh1}.o ${CMAKE_CURRENT_SOURCE_DIR}/tests/cdblock/sh1_only.s
		COMMAND ${CHEVOZ_SH_LD} -Ttext=0 -e 0 -o ${_sh1}.elf ${_sh1}.o
		COMMAND ${CHEVOZ_SH_OBJCOPY} -O binary -j .text ${_sh1}.elf ${_sh1}.bin
		DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/cdblock/sh1_only.s
		COMMENT "Assembling sh1_only.s for the SH-1 (-isa=sh)")
	add_custom_target(cdblock_sh1_only_image ALL DEPENDS ${_sh1}.bin)
	add_dependencies(test_cdblock_sh1_only cdblock_sh1_only_image)
	add_test(NAME cdblock_sh1_only COMMAND test_cdblock_sh1_only ${_sh1}.bin)
	add_test(NAME cdblock_sh1_isa COMMAND ${CMAKE_COMMAND} -DAS=${CHEVOZ_SH_AS}
		-DSOURCE=${CMAKE_CURRENT_SOURCE_DIR}/tests/cdblock/sh2_only.s -DOUT=${CMAKE_CURRENT_BINARY_DIR}/sh2_only
		-P ${CMAKE_CURRENT_SOURCE_DIR}/tests/cdblock/sh1_isa.cmake)
	# The board on the native's bus (#179): host_board.s, the test firmware, answers a command through CR1-CR4 with
	# HIRQ and the SCU interrupt, reads a sector of a test image with the board's drive and hands it to the host
	# through the data port; the state, CDOFF and CDON with it.
	set(_hb ${CMAKE_CURRENT_BINARY_DIR}/host_board)
	add_custom_command(OUTPUT ${_hb}.bin
		COMMAND ${CHEVOZ_SH_AS} -isa=sh -o ${_hb}.o ${CMAKE_CURRENT_SOURCE_DIR}/tests/cdblock/host_board.s
		COMMAND ${CHEVOZ_SH_LD} -Ttext=0 -e 0 -o ${_hb}.elf ${_hb}.o
		COMMAND ${CHEVOZ_SH_OBJCOPY} -O binary -j .text ${_hb}.elf ${_hb}.bin
		DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/cdblock/host_board.s
		COMMENT "Assembling host_board.s for the SH-1 (-isa=sh)")
	add_custom_target(cd_host_board_image ALL DEPENDS ${_hb}.bin)
	add_executable(test_cd_host_board tests/cd/host_board.cpp)
	target_link_libraries(test_cd_host_board PRIVATE chevoz_core)
	add_dependencies(test_cd_host_board cd_host_board_image)
	add_test(NAME cd_host_board COMMAND test_cd_host_board ${_hb}.bin)
else()
	message(STATUS "sh2eb-elf binutils not in ${SATURN_TOOLCHAIN}/bin: cdblock_sh1_only, cdblock_sh1_isa and cd_host_board not registered")
endif()

# chevoz_headless --gdb driven by the toolchain's own gdb in batch mode (cheviman/saturn-fullset#688): tests/debug/gdb/target.c built with -g as
# a boot ROM; a breakpoint in main, a C line stepped, a local and a global printed, a watchpoint on the program's write
# (its control, built without the write, must not stop), the slave stopped in its job, and the state at frame 120
# with all those stops resumed equal to the run's without them. Needs the toolchain's gcc and gdb besides binutils.
find_program(CHEVOZ_SH_GCC sh2eb-elf-gcc HINTS ${SATURN_TOOLCHAIN}/bin NO_DEFAULT_PATH)
find_program(CHEVOZ_SH_GDB sh2eb-elf-gdb HINTS ${SATURN_TOOLCHAIN}/bin NO_DEFAULT_PATH)
# vram_map's writers by the source's functions (#321), on a program built here with what it inlines.
if(Python3_Interpreter_FOUND AND CHEVOZ_SH_GCC AND CHEVOZ_SH_OBJCOPY)
	add_test(NAME debug_who COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/who.py
		$<TARGET_FILE:chevoz_headless> ${CHEVOZ_SH_GCC} ${CHEVOZ_SH_OBJCOPY} ${CMAKE_CURRENT_BINARY_DIR}/debug-who-test)
endif()
if(Python3_Interpreter_FOUND AND CHEVOZ_SH_GCC AND CHEVOZ_SH_OBJCOPY AND CHEVOZ_SH_GDB)
	add_test(NAME debug_gdb COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/gdb.py
		$<TARGET_FILE:chevoz_headless> ${CHEVOZ_SH_GCC} ${CHEVOZ_SH_OBJCOPY} ${CHEVOZ_SH_GDB} ${CMAKE_CURRENT_BINARY_DIR}/debug-gdb-test)
	# Alone: one of its checks sets gdb's remotetimeout to 1 s, which other tests' load can outlast.
	set_tests_properties(debug_gdb PROPERTIES RUN_SERIAL TRUE)
else()
	message(STATUS "Python 3, or sh2eb-elf-gcc, -objcopy or -gdb not in ${SATURN_TOOLCHAIN}/bin: debug_gdb not registered")
endif()
# chevoz's own boot ROM (#335, firmware/bootrom): for the checks that must run with no console BIOS, built when the
# toolchain's gcc is there, and used only by a run that names its file as the BIOS. bootrom boots a disc made by the
# test on it and runs a program that calls its services; the controls, a disc with no IP.BIN header and one with no
# file, stop with the reason on the SCI.
if(CHEVOZ_SH_GCC AND CHEVOZ_SH_OBJCOPY)
	set(_bootrom_dir ${CMAKE_CURRENT_SOURCE_DIR}/firmware/bootrom)
	set(_bootrom ${CMAKE_CURRENT_BINARY_DIR}/chevoz-bootrom)
	add_custom_command(OUTPUT ${_bootrom}.bin
		COMMAND ${CHEVOZ_SH_GCC} -m2 -mb -Os -ffreestanding -fno-tree-loop-distribute-patterns -nostdlib -Wall -Wextra
			-T ${_bootrom_dir}/bootrom.ld ${_bootrom_dir}/start.S ${_bootrom_dir}/boot.c
			${_bootrom_dir}/backup.c -lgcc -o ${_bootrom}.elf
		COMMAND ${CHEVOZ_SH_OBJCOPY} -O binary ${_bootrom}.elf ${_bootrom}.bin
		DEPENDS ${_bootrom_dir}/bootrom.ld ${_bootrom_dir}/bootrom.h ${_bootrom_dir}/start.S ${_bootrom_dir}/boot.c
			${_bootrom_dir}/backup.c
		COMMENT "Building chevoz's boot ROM for the checks")
	add_custom_target(bootrom ALL DEPENDS ${_bootrom}.bin)
	if(Python3_Interpreter_FOUND)
		add_test(NAME bootrom COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/machine/bootrom.py
			$<TARGET_FILE:chevoz_headless> ${_bootrom}.bin ${CHEVOZ_SH_GCC} ${CHEVOZ_SH_OBJCOPY}
			${CMAKE_CURRENT_BINARY_DIR}/bootrom-test)
		# Its backup library (backup.c, #361): every function on both memories, and the images they leave.
		add_test(NAME bootrom_backup COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/machine/bup.py
			$<TARGET_FILE:chevoz_headless> ${_bootrom}.bin ${CHEVOZ_SH_GCC} ${CHEVOZ_SH_OBJCOPY}
			${CMAKE_CURRENT_BINARY_DIR}/bup-test)
	endif()
else()
	message(STATUS "sh2eb-elf-gcc or -objcopy not in ${SATURN_TOOLCHAIN}/bin: the boot ROM is not built, bootrom not registered")
endif()

# The SCI's other end (#348): tests/headless/sci/program.c built as a boot ROM, echoing a file's bytes (--sci-in) and
# this PC's over TCP (--sci-port), and two headless joined (--sci-link).
if(Python3_Interpreter_FOUND AND CHEVOZ_SH_GCC AND CHEVOZ_SH_OBJCOPY)
	foreach(_sci echo port link dma)
		add_test(NAME headless_sci_${_sci} COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/headless/sci_${_sci}.py
			$<TARGET_FILE:chevoz_headless> ${CHEVOZ_SH_GCC} ${CHEVOZ_SH_OBJCOPY} ${CMAKE_CURRENT_BINARY_DIR}/sci-${_sci}-test)
	endforeach()
else()
	message(STATUS "Python 3, or sh2eb-elf-gcc or -objcopy not in ${SATURN_TOOLCHAIN}/bin: headless_sci_echo, _port, _link and _dma not registered")
endif()

# The MCP's breakpoints and reads by symbol and file:line (#291): target.c built as gdb.py builds it, every symbol nm lists
# and every line gdb's info line answers set as a breakpoint, a line's and a symbol's breakpoint hit where they say;
# the controls: the -DCONTROL build's ELF and the ELF rebuilt since load are refused.
find_program(CHEVOZ_SH_NM sh2eb-elf-nm HINTS ${SATURN_TOOLCHAIN}/bin NO_DEFAULT_PATH)
if(Python3_Interpreter_FOUND AND CHEVOZ_SH_GCC AND CHEVOZ_SH_OBJCOPY AND CHEVOZ_SH_GDB AND CHEVOZ_SH_NM)
	add_test(NAME debug_symbols COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/debug/symbols.py
		$<TARGET_FILE:chevoz_headless> ${CHEVOZ_SH_GCC} ${CHEVOZ_SH_OBJCOPY} ${CHEVOZ_SH_NM} ${CHEVOZ_SH_GDB}
		${CMAKE_CURRENT_BINARY_DIR}/debug-symbols-test)
else()
	message(STATUS "Python 3, or sh2eb-elf-gcc, -objcopy, -nm or -gdb not in ${SATURN_TOOLCHAIN}/bin: debug_symbols not registered")
endif()

# Our firmware for the CD block's SH-1 (#180): after the SH toolchain's programs are found.
add_subdirectory(firmware/cdblock)

# The SH-1 board's drive takes the console's times (#354): the ring check's seek at the drive link, and, with the
# toolchain that builds our firmware, the seeks as the host sees them. Their controls are the ODE (one step, no wait),
# whose times come out far under, so they must fail.
add_executable(test_cd_board_seek tests/cd/board_seek.cpp)
target_link_libraries(test_cd_board_seek PRIVATE chevoz_core)
add_test(NAME cd_board_ring COMMAND test_cd_board_seek --ring)
add_test(NAME cd_board_ring_control COMMAND test_cd_board_seek --ring --ode)
set_tests_properties(cd_board_ring_control PROPERTIES WILL_FAIL TRUE)
if(TARGET cdblock_fw_image)
	add_dependencies(test_cd_board_seek cdblock_fw_image)
	add_test(NAME cd_board_seek COMMAND test_cd_board_seek ${CMAKE_CURRENT_BINARY_DIR}/firmware/cdblock/cdblock_fw.bin)
	add_test(NAME cd_board_seek_control COMMAND test_cd_board_seek
		${CMAKE_CURRENT_BINARY_DIR}/firmware/cdblock/cdblock_fw.bin --ode)
	set_tests_properties(cd_board_seek_control PROPERTIES WILL_FAIL TRUE)
endif()

# The SCU DSP's DMAs: the hold ones (DMA05-08), with DMA01-04 and no DMA as the control, against htmlsaturn's
# bus accesses, Data RAM and registers (#10). The case file is generated (not in the repo):
# node tests/scu/export-dma.mjs <htmlsaturn> build/scu-dsp-dma.txt
add_executable(test_scu_dsp_dma tests/scu/dma.cpp)
target_link_libraries(test_scu_dsp_dma PRIVATE chevoz_core)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/scu-dsp-dma.txt)
	add_test(NAME scu_dsp_dma COMMAND test_scu_dsp_dma ${CMAKE_CURRENT_BINARY_DIR}/scu-dsp-dma.txt)
endif()

# The SCU DSP's ALU runs only for operation commands (#20): JMP, MVI, BTM, LPS and END leave Z/S/C as they were,
# so a conditional JMP or MVI tests the last operation's flags. The expected registers, flags and Data RAM are
# worked out from the SCU User's Manual's command pages (htmlsaturn still runs the ALU on every word).
add_executable(test_scu_dsp_alu tests/scu/alu.cpp)
target_link_libraries(test_scu_dsp_alu PRIVATE chevoz_core)
add_test(NAME scu_dsp_alu COMMAND test_scu_dsp_alu)
# The SCU DSP's step hook (cheviman/saturn-fullset#49): it sees every command executed, in order, and changes nothing of the run.
add_executable(test_scu_dsp_step_hook tests/scu/step_hook.cpp)
target_link_libraries(test_scu_dsp_step_hook PRIVATE chevoz_core)
add_test(NAME scu_dsp_step_hook COMMAND test_scu_dsp_step_hook)
add_executable(test_scu_dsp_end tests/scu/dsp_end.cpp)
target_link_libraries(test_scu_dsp_end PRIVATE chevoz_core)
add_test(NAME scu_dsp_end COMMAND test_scu_dsp_end)
# The SCU DSP's multiplier takes RX and RY as two's complement and AD2's Z looks at 48 bits (#196); its control is
# the same test against scu.h with RX and RY unsigned again, which fails the rows with a negative operand.
add_executable(test_scu_dsp_mul_sign tests/scu/mul_sign.cpp)
target_link_libraries(test_scu_dsp_mul_sign PRIVATE chevoz_core)
add_test(NAME scu_dsp_mul_sign COMMAND test_scu_dsp_mul_sign)
# The SCU DSP's DMA from data RAM to the bus steps by one rule for both counts (#197): work RAM-H a long word a
# write at 010B, the B-bus 16 bits a write, 2 x add bytes apart. Its control is scu.cpp with the count from data RAM
# stepping by add again, which fails it.
add_executable(test_scu_dsp_dma_step tests/scu/dma_step.cpp)
target_link_libraries(test_scu_dsp_dma_step PRIVATE chevoz_core)
add_test(NAME scu_dsp_dma_step COMMAND test_scu_dsp_dma_step)
# The SCU DSP's DMA from the bus to data RAM reads per area as the SCU bulletin's items 16 and 27 and the manual's
# pp. 132-134 give it, for both counts (#213): work RAM-H a long word a read at add 1. Its control is scu.cpp stepping
# add / 2 off the A-bus again, which fails it.
add_executable(test_scu_dsp_dma_read tests/scu/dma_read.cpp)
target_link_libraries(test_scu_dsp_dma_read PRIVATE chevoz_core)
add_test(NAME scu_dsp_dma_read COMMAND test_scu_dsp_dma_read)
# The SCU DSP's data RAM port counts its address across the four pages, writes and reads (#353; the manual's pp. 53
# and 54). Its control is scu.cpp holding the count in its page, which fails it.
add_executable(test_scu_dsp_data_port tests/scu/data_port.cpp)
target_link_libraries(test_scu_dsp_data_port PRIVATE chevoz_core)
add_test(NAME scu_dsp_data_port COMMAND test_scu_dsp_data_port)
# The SCU DSP's DMA with an immediate count of 00H moves 100H long words, both directions (#240), as Sega's Technical
# Bulletin #39 gives it: into data RAM the page is written again past 40H words. Its control is scu.cpp taking the
# setting as it is again, which moves nothing and fails it.
add_executable(test_scu_dsp_dma_zero_count tests/scu/dma_zero_count.cpp)
target_link_libraries(test_scu_dsp_dma_zero_count PRIVATE chevoz_core)
add_test(NAME scu_dsp_dma_zero_count COMMAND test_scu_dsp_dma_zero_count)
# A DSP program loads another into program RAM through the DMA (DMA D0,[PRG]) in each of its four forms and runs it
# (#241), as the SCU User's Manual's p. 89 gives the load. Its control is scu.cpp's decoding before #241, which
# ignored bit 10 and fails it.
add_executable(test_scu_dsp_dma_program tests/scu/dsp_dma_program.cpp)
target_link_libraries(test_scu_dsp_dma_program PRIVATE chevoz_core)
add_test(NAME scu_dsp_dma_program COMMAND test_scu_dsp_dma_program)
# The SCU DSP's DMA waits for the SCU's DMA engine (#250): started while a level's transfer runs, it reads what the
# level wrote and ends after it, T0 set and DSTA's DDWT meanwhile; with the engine free, or without the system clock,
# it runs whole at its start. Before #250 it read the VRAM before the level wrote it, as the boot ROM 1.003's sound.
add_executable(test_scu_dsp_dma_wait tests/scu/dsp_dma_wait.cpp)
target_link_libraries(test_scu_dsp_dma_wait PRIVATE chevoz_core)
add_test(NAME scu_dsp_dma_wait COMMAND test_scu_dsp_dma_wait)
# The SCU DSP's program on the system clock (#224): a command every two SH-2 cycles, its DMA's T0, the end
# interrupt on END's cycle and a program with no END. Its control is the native before #224, which ran it whole.
add_executable(test_scu_dsp_time tests/scu/dsp_time.cpp)
target_link_libraries(test_scu_dsp_time PRIVATE chevoz_core)
add_test(NAME scu_dsp_time COMMAND test_scu_dsp_time)

# The SCU's DMA levels 0-2, its interrupt controller and its timers 0 and 1, against the SCU User's Manual (third
# version) and Sega's SCU bulletin (items 01-36) and Technical Bulletin cheviman/saturn-fullset#39 (#98): each case names its page or item.
add_executable(test_scu_dma_levels tests/scu/dma_levels.cpp)
target_link_libraries(test_scu_dma_levels PRIVATE chevoz_core)
add_test(NAME scu_dma_levels COMMAND test_scu_dma_levels)
add_executable(test_scu_interrupts tests/scu/interrupts.cpp)
target_link_libraries(test_scu_interrupts PRIVATE chevoz_core)
add_test(NAME scu_interrupts COMMAND test_scu_interrupts)
# ASR0's A-bus settings and a cartridge that holds WAIT, which only this test has (#228): the console's reads of
# cheviman/saturn-fullset#29. Its control is the source before #228, which gives the right data with the external wait
# off too.
add_executable(test_scu_abus tests/scu/abus.cpp)
target_link_libraries(test_scu_abus PRIVATE chevoz_core)
add_test(NAME scu_abus COMMAND test_scu_abus)
# The SAROO's 4 MB RAM cartridge (--cart ram-4m-saroo, #228): which of its reads are late, by arithmetic on its FPGA's
# figures. Its control is RAM_4M_SAROO with no holdsWait.
add_executable(test_cart_saroo_ram tests/cart/saroo_ram.cpp)
target_link_libraries(test_cart_saroo_ram PRIVATE chevoz_core)
add_test(NAME cart_saroo_ram COMMAND test_cart_saroo_ram)
add_executable(test_scu_timers tests/scu/timers.cpp)
target_link_libraries(test_scu_timers PRIVATE chevoz_core)
add_test(NAME scu_timers COMMAND test_scu_timers)
# The SCU DMA's time (#126): a transfer ends when its destination has taken its writes, one level at a time.
add_executable(test_scu_dma_timing tests/scu/dma_timing.cpp)
target_link_libraries(test_scu_dma_timing PRIVATE chevoz_core)
add_test(NAME scu_dma_timing COMMAND test_scu_dma_timing)
# A level's end held behind SR's mask (#314): the rows of the console's dma_stale 0.3.0 and 0.4.0.
add_executable(test_scu_dma_end_held tests/scu/dma_end_held.cpp)
target_link_libraries(test_scu_dma_end_held PRIVATE chevoz_core)
add_test(NAME scu_dma_end_held COMMAND test_scu_dma_end_held)
# The console's count of a level-2 DMA into sound RAM (#206): the master's adds from D2EN to the end interrupt, against
# the console's figures (spec/sgl/records/pcm_console.txt), with its two controls.
add_executable(test_scu_dma_sound_count tests/scu/dma_sound_count.cpp)
target_link_libraries(test_scu_dma_sound_count PRIVATE chevoz_machine)
add_test(NAME scu_dma_sound_count COMMAND test_scu_dma_sound_count)
# A write add of 2 into work RAM-H as the console copies it (#272): each long word at its destination rounded down to 4,
# the destination 2 bytes on a long word, so 5 to 8 bytes land past the fourth on the first long word. The rule is the
# console's (spec/sgl/system.md, slTransferEntry), counts 1 to 8; its controls, add 4 into work RAM-H and add 2 into
# VDP2 VRAM, copy exactly. Against the native before #272 its 5- to 8-byte cases fail.
add_executable(test_scu_dma_write_add_wramh tests/scu/dma_write_add_wramh.cpp)
target_link_libraries(test_scu_dma_write_add_wramh PRIVATE chevoz_core)
add_test(NAME scu_dma_write_add_wramh COMMAND test_scu_dma_write_add_wramh)

# The SMPC's peripheral ports as ST-169-R1 section 3.3 and Sega's peripheral bulletins describe them (#18): each
# controller's INTBACK bytes on port 1, on port 2 and through a 6P multitap, the batches of 32 OREGs with PDL and
# NPE, the 0-byte port mode, and the Stunner's lines in SH-2 direct mode and its H/V latch; the expected bytes are
# written from the manual's tables.
add_executable(test_smpc_peripherals tests/smpc/peripherals.cpp)
target_link_libraries(test_smpc_peripherals PRIVATE chevoz_core)
add_test(NAME smpc_peripherals COMMAND test_smpc_peripherals)

# The SMPC's commands checked against ST-169-R1 (#99): OREG31, SF, the effect and the time of each one.
add_executable(test_smpc_commands tests/smpc/commands.cpp)
target_link_libraries(test_smpc_commands PRIVATE chevoz_machine)   # SYSRES and the clock change need every chip (#101, #102)
add_test(NAME smpc_commands COMMAND test_smpc_commands)

# The machine powers on again in one process (#130): two SH-2 programs written here stand for the BIOS; the first
# one powered on again after the other ends every field as at its first power-on, the process's own start. Each
# order once, so each program is the reference of a process.
add_executable(test_machine_power_on_again tests/machine/power_on_again.cpp)
target_link_libraries(test_machine_power_on_again PRIVATE chevoz_machine)
add_test(NAME machine_power_on_again_ab COMMAND test_machine_power_on_again ab)
add_test(NAME machine_power_on_again_ba COMMAND test_machine_power_on_again ba)
# The bus's RAMs start zeroed wherever it is built (#118): a bus constructed over dirty memory reads zeros in work
# RAM-H and -L, the sound RAM and the BIOS ROM; VDP1 VRAM, zeroed before too, is the control.
add_executable(test_machine_ram_power_on tests/machine/ram_power_on.cpp)
target_link_libraries(test_machine_ram_power_on PRIVATE chevoz_core)
add_test(NAME machine_ram_power_on COMMAND test_machine_ram_power_on)
# The Action Replay cartridge (#295): its two AT29C010A flash chips' commands per byte lane (product identification,
# the sector program with DATA polling and the toggle bit, software data protection, the boot block lockout), the
# mirror, the ID 0x5C, the DRAM at 0x22400000 and the Comms Link's registers, by themselves and through SystemBus,
# written from the datasheet (Atmel 0394F-FLASH-02/03) and Charles MacDonald's notes. Needs no exported file.
add_executable(test_cart_action_replay tests/cart/action_replay.cpp)
target_link_libraries(test_cart_action_replay PRIVATE chevoz_core)
add_test(NAME cart_action_replay COMMAND test_cart_action_replay)

# A save state as untrusted input (#131): every field a chip takes as an index, a count or a length, out of range, is
# refused and the machine stays as it was.
add_executable(test_machine_state_corrupt tests/machine/state_corrupt.cpp)
target_link_libraries(test_machine_state_corrupt PRIVATE chevoz_machine)
add_test(NAME machine_state_corrupt COMMAND test_machine_state_corrupt ${CMAKE_CURRENT_BINARY_DIR})
# The drive's second disc in the save state (#312): which disc is in, which one it is.
add_executable(test_machine_state_drive_disc tests/machine/state_drive_disc.cpp)
target_link_libraries(test_machine_state_drive_disc PRIVATE chevoz_machine)
add_test(NAME machine_state_drive_disc COMMAND test_machine_state_drive_disc ${CMAKE_CURRENT_BINARY_DIR})
# The scheduler's events at their own cycle (#150): an SH-2 program stands for the BIOS and sets an SCU DMA level on
# V-Blank-IN, V-Blank-OUT and timer 0; each transfer's first write starts on its event's cycle.
add_executable(test_machine_event_cycle tests/machine/event_cycle.cpp)
target_link_libraries(test_machine_event_cycle PRIVATE chevoz_machine)
add_test(NAME machine_event_cycle COMMAND test_machine_event_cycle)
# The RTC advances by each field's emulated time (#215), NTSC and PAL, 320 and 352; the fixed figure of before
# (1001/60 or 20 ms a field) reads less.
add_executable(test_machine_rtc_frame tests/machine/rtc_frame.cpp)
target_link_libraries(test_machine_rtc_frame PRIVATE chevoz_machine)
add_test(NAME machine_rtc_frame COMMAND test_machine_rtc_frame)
# The SH-2s see the SCSP at sample grain (#201): an SH-2 program stands for the BIOS, polls MCIPD and clears bit 10
# through MCIRE; it counts one edge a sample, the control (segments cut at the events only) fewer.
add_executable(test_machine_scsp_sample_grain tests/machine/scsp_sample_grain.cpp)
target_link_libraries(test_machine_scsp_sample_grain PRIVATE chevoz_machine)
add_test(NAME machine_scsp_sample_grain COMMAND test_machine_scsp_sample_grain)
# The notice of the SCSP's DSP writing its ring over what the program put in sound RAM (#328): SNDOFF and sound RAM
# filled give one, with MPRO cleared first none; who wrote (an SH-2, the SCU's DMA and its DSP's, the 68000), the program
# and the ring set again, a SYSRES; the state is the same with the watch and without it.
add_executable(test_machine_dsp_ring_watch tests/machine/dsp_ring_watch.cpp)
target_link_libraries(test_machine_dsp_ring_watch PRIVATE chevoz_machine)
add_test(NAME machine_dsp_ring_watch COMMAND test_machine_dsp_ring_watch)
# --events-sound's lines (#353): the SH-2's and the SCU DMA's accesses to sound RAM and the 68000's writes there, with
# who, the address and the value; a range keeps its bytes only; off none; the state is the same.
add_executable(test_machine_sound_ram_events tests/machine/sound_ram_events.cpp)
target_link_libraries(test_machine_sound_ram_events PRIVATE chevoz_machine)
add_test(NAME machine_sound_ram_events COMMAND test_machine_sound_ram_events)

# The time per frame of a crashed program (#122): both SH-2s in an exception loop, R15 walking down.
add_executable(test_machine_exception_storm tests/machine/exception_storm.cpp)
target_link_libraries(test_machine_exception_storm PRIVATE chevoz_machine)
add_test(NAME machine_exception_storm COMMAND test_machine_exception_storm ${CMAKE_CURRENT_BINARY_DIR}/exception_storm.log)
# The slave's clock against the system clock across the doorbell's bursts (#267).
add_executable(test_machine_slave_clock tests/machine/slave_clock.cpp)
target_link_libraries(test_machine_slave_clock PRIVATE chevoz_machine)
add_test(NAME machine_slave_clock COMMAND test_machine_slave_clock)
# The slave's SMPC command and SCU DMA timed from its own write (#305).
add_executable(test_machine_slave_write_time tests/machine/slave_write_time.cpp)
target_link_libraries(test_machine_slave_write_time PRIVATE chevoz_machine)
add_test(NAME machine_slave_write_time COMMAND test_machine_slave_write_time)
# The bus the two SH-2s share: the console's figures with both at once (#307).
add_executable(test_machine_dual_bus tests/machine/dual_bus.cpp)
target_link_libraries(test_machine_dual_bus PRIVATE chevoz_machine)
add_test(NAME machine_dual_bus COMMAND test_machine_dual_bus)

# CCR writes one after the other each land, the purge among them (#347).
add_executable(test_machine_ccr_flush tests/machine/ccr_flush.cpp)
target_link_libraries(test_machine_ccr_flush PRIVATE chevoz_machine)
add_test(NAME machine_ccr_flush COMMAND test_machine_ccr_flush)
# The player's settings file (#91): written, read back after a restart, a game's value over the global one.
add_executable(test_app_settings tests/app/settings.cpp src/app/settings.cpp src/machine/host_text.cpp)
target_include_directories(test_app_settings PRIVATE src)
add_test(NAME app_settings COMMAND test_app_settings ${CMAKE_CURRENT_BINARY_DIR})
# The save state's slot files: date, frame, thumbnail and state read back, a foreign or cut file an empty slot.
add_executable(test_app_state_slots tests/app/state_slots.cpp src/app/state_slots.cpp src/machine/host_text.cpp)
target_include_directories(test_app_state_slots PRIVATE src)
add_test(NAME app_state_slots COMMAND test_app_state_slots ${CMAKE_CURRENT_BINARY_DIR})
# chevoz_headless on files under a folder named with letters no one code page writes (#356).
if(Python3_Interpreter_FOUND)
	add_test(NAME headless_host_names COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/headless/host_names.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/host-names-headless-test)
endif()
# The log file: std::cerr and std::clog line by line with the time, two threads' lines whole, the run before's kept.
add_executable(test_app_log_file tests/app/log_file.cpp src/app/log_file.cpp src/machine/host_text.cpp)
target_include_directories(test_app_log_file PRIVATE src)
find_package(Threads REQUIRED)
target_link_libraries(test_app_log_file PRIVATE Threads::Threads)
add_test(NAME app_log_file COMMAND test_app_log_file ${CMAKE_CURRENT_BINARY_DIR})

# ============================================================================
#   chevoz: the emulator with a window (#88), in layers. The user layer (window, video, audio, input, disc and BIOS)
#   always; the development layer (#92) on top only with CHEVOZ_DEV_LAYER, so a build without it proves the user
#   layer stands alone. SDL3 for the window, audio, gamepads and file dialogs, SDL_GPU to present, Dear ImGui (its
#   SDL_GPU backend) for every menu. Both pinned submodules: SDL3 is zlib, ImGui MIT.
# ============================================================================
option(CHEVOZ_WINDOW "Build chevoz, the emulator with a window" ON)
option(CHEVOZ_DEV_LAYER "Build chevoz's development layer (#92) into the window" ON)
if(CHEVOZ_WINDOW)
	set(SDL_SHARED OFF CACHE BOOL "" FORCE)
	set(SDL_STATIC ON CACHE BOOL "" FORCE)
	set(SDL_TEST_LIBRARY OFF CACHE BOOL "" FORCE)
	set(SDL_TESTS OFF CACHE BOOL "" FORCE)
	set(SDL_EXAMPLES OFF CACHE BOOL "" FORCE)
	set(SDL_INSTALL OFF CACHE BOOL "" FORCE)
	# XTEST only synthesises X11 input for other programs; chevoz reads input, so a Linux machine builds without
	# libxtst-dev (SDL3 stops at configure otherwise, measured on Ubuntu 24.04 in WSL).
	set(SDL_X11_XTEST OFF CACHE BOOL "" FORCE)
	# SDL and Dear ImGui stay at their tags in git and untouched in the checkout; chevoz's changes to them (#293:
	# Direct3D 12's software adapter on request, and no write through NULL on a lost device) are applied from
	# third_party/patches to copies of the files they touch in the build folder, which the build compiles in place of
	# the originals (#294: cmake/patches.cmake says why; each patch's header says what it changes and why it isn't
	# upstream).
	include(cmake/patches.cmake)
	set(SDL_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/SDL)
	set(SDL_PATCHED ${CMAKE_CURRENT_BINARY_DIR}/patched/SDL)
	chevoz_patch_copies(${SDL_DIR} ${SDL_PATCHED} SDL_PATCHED_FILES
		${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/SDL/0001-d3d12-warp-adapter.patch)
	add_subdirectory(third_party/SDL EXCLUDE_FROM_ALL)
	chevoz_compile_patched(SDL3-static ${SDL_DIR} ${SDL_PATCHED} ${SDL_PATCHED_FILES})

	set(IMGUI_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/imgui)
	set(IMGUI_PATCHED ${CMAKE_CURRENT_BINARY_DIR}/patched/imgui)
	chevoz_patch_copies(${IMGUI_DIR} ${IMGUI_PATCHED} IMGUI_PATCHED_FILES
		${CMAKE_CURRENT_SOURCE_DIR}/third_party/patches/imgui/0001-sdlgpu3-lost-device.patch)
	add_library(chevoz_imgui STATIC
		${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
		${IMGUI_DIR}/backends/imgui_impl_sdl3.cpp ${IMGUI_DIR}/backends/imgui_impl_sdlgpu3.cpp)
	chevoz_compile_patched(chevoz_imgui ${IMGUI_DIR} ${IMGUI_PATCHED} ${IMGUI_PATCHED_FILES})
	target_include_directories(chevoz_imgui PUBLIC ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	target_link_libraries(chevoz_imgui PUBLIC SDL3::SDL3-static)
	if(MSVC)
		target_compile_options(chevoz_imgui PRIVATE /W3)   # third-party code: not held to the emulator's /W4
	endif()
	# On macOS the backend's metallib shaders need macOS 14 and the package runs from 12: the backend's file sees
	# SDL_GetGPUShaderFormats without METALLIB, so it takes its MSL source (src/app/imgui_shader_formats.cpp, #279).
	if(APPLE)
		target_sources(chevoz_imgui PRIVATE src/app/imgui_shader_formats.cpp)
		set_source_files_properties(${IMGUI_PATCHED}/backends/imgui_impl_sdlgpu3.cpp PROPERTIES
			COMPILE_DEFINITIONS "SDL_GetGPUShaderFormats=chevoz_imgui_shader_formats")
	endif()

	# The fonts go inside the executable (OFL, each folder with its licence): Inter for the interface, JetBrains Mono
	# for numbers and addresses, Font Awesome 7 Free's solid and regular sets for the icons (CREDITS.md).
	set(FONT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/third_party/fonts)
	set(FONT_NAMES font_inter_regular font_inter_semibold font_mono_regular font_fa_solid font_fa_regular)
	set(FONT_FILES ${FONT_DIR}/inter/Inter-Regular.ttf ${FONT_DIR}/inter/Inter-SemiBold.ttf
		${FONT_DIR}/jetbrains-mono/JetBrainsMono-Regular.ttf ${FONT_DIR}/fontawesome/fa-solid-900.otf
		${FONT_DIR}/fontawesome/fa-regular-400.otf)
	set(FONTS_CPP ${CMAKE_CURRENT_BINARY_DIR}/generated/fonts.cpp)
	add_custom_command(OUTPUT ${FONTS_CPP}
		COMMAND ${CMAKE_COMMAND} "-DOUT=${FONTS_CPP}" "-DNAMES=${FONT_NAMES}" "-DFILES=${FONT_FILES}"
			-P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
		DEPENDS ${FONT_FILES} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
		COMMENT "Embedding chevoz's fonts"
		VERBATIM)

	# The GPU's composer (#383): the frame written down for a compute shader, and the shader, compiled beforehand for
	# Direct3D 12, Vulkan and Metal (tools/gpu_shaders.py), inside the program.
	set(COMPOSE_SHADERS ${CMAKE_CURRENT_SOURCE_DIR}/src/vdp2_gpu/compiled/compose.dxbc
		${CMAKE_CURRENT_SOURCE_DIR}/src/vdp2_gpu/compiled/compose.spv ${CMAKE_CURRENT_SOURCE_DIR}/src/vdp2_gpu/compiled/compose.metal)
	set(COMPOSE_SHADERS_CPP ${CMAKE_CURRENT_BINARY_DIR}/generated/compose_shaders.cpp)
	add_custom_command(OUTPUT ${COMPOSE_SHADERS_CPP}
		COMMAND ${CMAKE_COMMAND} "-DOUT=${COMPOSE_SHADERS_CPP}" "-DNAMES=compose_dxbc;compose_spv;compose_metal"
			"-DFILES=${COMPOSE_SHADERS}" -P ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
		DEPENDS ${COMPOSE_SHADERS} ${CMAKE_CURRENT_SOURCE_DIR}/cmake/embed.cmake
		COMMENT "Embedding the GPU composer's shaders"
		VERBATIM)
	add_library(chevoz_vdp2_gpu STATIC src/vdp2_gpu/frame_plan.cpp src/vdp2_gpu/gpu_composer.cpp ${COMPOSE_SHADERS_CPP})
	target_link_libraries(chevoz_vdp2_gpu PUBLIC chevoz_machine SDL3::SDL3-static)

	# The GPU's pictures against the processor's, dot by dot, on every GPU the computer lends (77, no GPU: skipped).
	# Frames made up from seeds; the control, the same with shaders that have a rule broken, has to differ.
	add_executable(test_vdp2_gpu_random tests/vdp2_gpu/random.cpp tests/vdp2_gpu/compare.cpp)
	target_link_libraries(test_vdp2_gpu_random PRIVATE chevoz_vdp2_gpu)
	add_test(NAME vdp2_gpu_random COMMAND test_vdp2_gpu_random)
	add_test(NAME vdp2_gpu_random_control COMMAND test_vdp2_gpu_random --control)
	set_tests_properties(vdp2_gpu_random_control PROPERTIES
		ENVIRONMENT "CHEVOZ_GPU_SHADERS=${CMAKE_CURRENT_SOURCE_DIR}/tests/vdp2_gpu/control")
	set(VDP2_GPU_TESTS vdp2_gpu_random vdp2_gpu_random_control)
	# The vdp2_* tests' own scenes: each test built again, unchanged, with a Vdp2 that shows every render() to the GPU.
	foreach(scene compose sprite_layer window_offset rotation cells display_off line_tables cycles)
		add_executable(test_vdp2_gpu_${scene} tests/vdp2/${scene}.cpp src/vdp2/vdp2.cpp tests/vdp2_gpu/seen.cpp tests/vdp2_gpu/compare.cpp)
		target_compile_definitions(test_vdp2_gpu_${scene} PRIVATE VDP2_RENDER_SEEN)
		if(MSVC)
			target_compile_options(test_vdp2_gpu_${scene} PRIVATE "/FI${CMAKE_CURRENT_SOURCE_DIR}/tests/vdp2_gpu/seen.h")
		else()
			target_compile_options(test_vdp2_gpu_${scene} PRIVATE "SHELL:-include \"${CMAKE_CURRENT_SOURCE_DIR}/tests/vdp2_gpu/seen.h\"")
		endif()
		target_link_libraries(test_vdp2_gpu_${scene} PRIVATE chevoz_vdp2_gpu)
		if(NOT scene STREQUAL cells)
			add_test(NAME vdp2_gpu_${scene} COMMAND test_vdp2_gpu_${scene})
			list(APPEND VDP2_GPU_TESTS vdp2_gpu_${scene})
		elseif(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/vdp2-cells.txt)
			add_test(NAME vdp2_gpu_cells COMMAND test_vdp2_gpu_cells ${CMAKE_CURRENT_BINARY_DIR}/vdp2-cells.txt)
			list(APPEND VDP2_GPU_TESTS vdp2_gpu_cells)
		endif()
	endforeach()
	set_tests_properties(${VDP2_GPU_TESTS} PROPERTIES SKIP_RETURN_CODE 77)
	# And a game's frames, with both composers' times, or a whole run drawn by one of them (--drawn-by), with its time and its
	# end state: run by hand (bench_vdp2_gpu <disc> <frames> <BIOS>).
	add_executable(bench_vdp2_gpu tests/vdp2_gpu/bench.cpp tests/vdp2_gpu/compare.cpp src/headless/frame_io.cpp)
	target_link_libraries(bench_vdp2_gpu PRIVATE chevoz_vdp2_gpu)

	# stb_image decodes the gallery's pictures (#90): the SDK's copy of the header (saturn-fullset's
	# tools/third_party/stb, public domain or MIT, #300), built as third-party code with no warnings of ours, PNG and
	# JPEG only.
	add_library(chevoz_stb_image OBJECT src/app/stb_image.c)
	target_include_directories(chevoz_stb_image PUBLIC ${FULLSET_COPIES}/tools/third_party/stb)
	if(MSVC)
		target_compile_options(chevoz_stb_image PRIVATE /W0)
	else()
		target_compile_options(chevoz_stb_image PRIVATE -w)
	endif()

	# The font files are sources of chevoz's too, though nothing compiles them: fonts.cpp is generated, so CMake's file
	# API would not say what is inside it, and the package asks it whose licences the program needs (saturn-fullset#878).
	add_executable(chevoz WIN32 src/app/main.cpp src/app/core_thread.cpp src/headless/replay.cpp src/headless/frame_io.cpp src/app/present.cpp src/app/pad_input.cpp
	src/app/ui_theme.cpp src/app/ui_hints.cpp src/app/ui_user.cpp src/app/ui_settings.cpp src/app/settings.cpp src/app/player_settings.cpp
	src/app/state_slots.cpp src/app/log_file.cpp src/app/texture_cache.cpp src/app/library.cpp src/app/covers.cpp
	src/app/pictures.cpp src/app/ui_gallery.cpp src/app/gpu_watch.cpp src/app/start_report.cpp
	src/app/mcp_window.cpp src/headless/mcp.cpp src/headless/mcp_heaps.cpp src/headless/alerts_run.cpp $<TARGET_OBJECTS:chevoz_stb_image> ${FONTS_CPP} ${FONT_FILES})
	target_include_directories(chevoz PRIVATE ${FULLSET_COPIES}/tools/third_party/stb)
	target_link_libraries(chevoz PRIVATE chevoz_machine chevoz_vdp2_gpu chevoz_imgui satdsp_dis)
	# The window's program on files under a folder named with letters no one code page writes (#356).
	if(Python3_Interpreter_FOUND)
		add_test(NAME app_host_names_window COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/app/host_names.py
			$<TARGET_FILE:chevoz> ${CMAKE_CURRENT_BINARY_DIR}/host-names-window-test)
	endif()
	# What the window says when it can't start or crashes (#374), by the window's program and one that crashes.
	add_executable(test_app_start_report tests/app/start_report.cpp src/app/start_report.cpp src/app/log_file.cpp src/machine/host_text.cpp)
	target_include_directories(test_app_start_report PRIVATE src)
	target_link_libraries(test_app_start_report PRIVATE SDL3::SDL3-static Threads::Threads)
	if(Python3_Interpreter_FOUND)
		add_test(NAME app_start_failures COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/app/start_failures.py
			$<TARGET_FILE:chevoz> $<TARGET_FILE:test_app_start_report> ${CMAKE_CURRENT_BINARY_DIR}/start-failures-test)
	endif()
	# A game's own cartridge (#91), by the window's program without a window: --frames with --data.
	if(Python3_Interpreter_FOUND)
		add_test(NAME app_game_cart COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/app/game_cart.py
			$<TARGET_FILE:chevoz> ${CMAKE_CURRENT_BINARY_DIR}/game-cart-test)
	endif()
	if(CHEVOZ_DEV_LAYER)
		target_sources(chevoz PRIVATE src/app/ui_dev.cpp src/app/ui_video.cpp src/app/ui_debug.cpp src/app/ui_heaps.cpp)
		target_compile_definitions(chevoz PRIVATE CHEVOZ_DEV_LAYER=1)
	endif()

	# The gallery's downloaded covers (#90) against a DAT and art served by file:// URLs: curl runs, no network.
	add_executable(test_app_covers tests/app/covers.cpp src/app/covers.cpp src/app/library.cpp)
	target_link_libraries(test_app_covers PRIVATE chevoz_machine SDL3::SDL3-static)
	add_test(NAME app_covers COMMAND test_app_covers ${CMAKE_CURRENT_BINARY_DIR}/covers-test)

	# The gallery driven by gamepad keys alone, headless: Dear ImGui's null backends (no window, no GPU), the
	# interface's real fonts, the grid's columns from the design's sizes (#90).
	add_executable(test_app_gallery tests/app/gallery.cpp src/app/ui_gallery.cpp src/app/library.cpp src/app/ui_theme.cpp src/app/ui_hints.cpp src/app/pad_input.cpp
		src/app/settings.cpp src/app/log_file.cpp
		${IMGUI_DIR}/backends/imgui_impl_null.cpp ${FONTS_CPP})
	target_link_libraries(test_app_gallery PRIVATE chevoz_machine chevoz_imgui)
	add_test(NAME app_gallery COMMAND test_app_gallery)
	# The first screen (#137), the same way: its three steps by the pad and by the pointer, and when it is shown.
	add_executable(test_app_setup tests/app/setup.cpp src/app/ui_gallery.cpp src/app/library.cpp src/app/ui_theme.cpp src/app/ui_hints.cpp src/app/pad_input.cpp
		src/app/settings.cpp src/app/log_file.cpp
		${IMGUI_DIR}/backends/imgui_impl_null.cpp ${FONTS_CPP})
	target_link_libraries(test_app_setup PRIVATE chevoz_machine chevoz_imgui)
	add_test(NAME app_setup COMMAND test_app_setup)
	# The pad's mapping per device (#91): SDL's names both ways, a device's choices through settings.ini; and the
	# 3D pad and the Arcade Racer (#260) against the headless --input's fields, so frame_io.cpp is in it.
	add_executable(test_app_pad_map tests/app/pad_map.cpp src/app/pad_input.cpp src/app/settings.cpp src/headless/frame_io.cpp)
	target_include_directories(test_app_pad_map PRIVATE src)
	target_link_libraries(test_app_pad_map PRIVATE chevoz_machine SDL3::SDL3-static)
	add_test(NAME app_pad_map COMMAND test_app_pad_map ${CMAKE_CURRENT_BINARY_DIR})
	# The core thread without a window (#91, #130): a state of an earlier frame is shown once loaded, and a save asked
	# for when a game closes isn't made by the next one.
	add_executable(test_app_core_thread tests/app/core_thread.cpp src/app/core_thread.cpp src/app/state_slots.cpp
		src/app/mcp_window.cpp src/headless/mcp.cpp src/headless/mcp_heaps.cpp src/headless/alerts_run.cpp
		src/app/log_file.cpp src/app/pad_input.cpp src/app/settings.cpp src/headless/replay.cpp src/headless/frame_io.cpp)
	target_link_libraries(test_app_core_thread PRIVATE chevoz_machine SDL3::SDL3-static satdsp_dis)
	add_test(NAME app_core_thread COMMAND test_app_core_thread ${CMAKE_CURRENT_BINARY_DIR})
	# The window's --record and --replay (#261): its core thread records a run whose picture follows the pad, and
	# chevoz_headless replays the recording to the same frame hashes.
	add_executable(test_app_record_replay tests/app/record_replay.cpp src/app/core_thread.cpp src/headless/replay.cpp
		src/headless/frame_io.cpp src/app/state_slots.cpp src/app/pad_input.cpp src/app/settings.cpp)
	target_link_libraries(test_app_record_replay PRIVATE chevoz_machine SDL3::SDL3-static)
	if(Python3_Interpreter_FOUND)
		add_test(NAME app_record_replay COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/app/record_replay.py
			$<TARGET_FILE:test_app_record_replay> $<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/record-replay-test)
	endif()
	# The host's own files under a folder named with letters no one code page writes (#356).
	add_executable(test_app_host_names tests/app/host_names.cpp src/app/core_thread.cpp src/app/state_slots.cpp
		src/app/pad_input.cpp src/app/settings.cpp src/app/log_file.cpp src/headless/replay.cpp src/headless/frame_io.cpp
		src/app/covers.cpp src/app/library.cpp src/app/pictures.cpp $<TARGET_OBJECTS:chevoz_stb_image>)
	target_include_directories(test_app_host_names PRIVATE ${FULLSET_COPIES}/tools/third_party/stb)
	target_link_libraries(test_app_host_names PRIVATE chevoz_machine SDL3::SDL3-static chevoz_imgui)
	add_test(NAME app_host_names COMMAND test_app_host_names ${CMAKE_CURRENT_BINARY_DIR}/host-names-test)
	# What the window says before a disc boots (#130): the BIOS's area, the region notice, the one-colour frame
	# and the no-picture notice, pure functions over synthetic headers and frames.
	add_executable(test_app_bios_region tests/app/bios_region.cpp src/machine/host_text.cpp)
	target_include_directories(test_app_bios_region PRIVATE src)
	target_link_libraries(test_app_bios_region PRIVATE SDL3::SDL3-static)
	add_test(NAME app_bios_region COMMAND test_app_bios_region ${CMAKE_CURRENT_BINARY_DIR})
	# The Settings page driven by the pad alone (#91): the user layer on ImGui's null backends, with ImGui built
	# again with assertions that fail in every build type (tests/app/imgui_test_config.h).
	set(PAGE_TEST_SOURCES src/app/core_thread.cpp src/headless/replay.cpp src/headless/frame_io.cpp src/app/pad_input.cpp src/app/ui_theme.cpp src/app/ui_hints.cpp src/app/ui_user.cpp
		src/app/ui_settings.cpp src/app/settings.cpp src/app/player_settings.cpp src/app/state_slots.cpp src/app/log_file.cpp
		src/app/texture_cache.cpp src/app/library.cpp src/app/covers.cpp ${FONTS_CPP})
	add_executable(test_app_settings_page tests/app/settings_page.cpp ${PAGE_TEST_SOURCES}
		${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
		${IMGUI_DIR}/backends/imgui_impl_null.cpp)
	target_include_directories(test_app_settings_page PRIVATE src tests ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	target_compile_definitions(test_app_settings_page PRIVATE "IMGUI_USER_CONFIG=\"app/imgui_test_config.h\"")
	target_link_libraries(test_app_settings_page PRIVATE chevoz_machine SDL3::SDL3-static)
	add_test(NAME app_settings_page COMMAND test_app_settings_page ${CMAKE_CURRENT_BINARY_DIR})
	# The pause guide driven by the pad alone over a running game (#90, #130): the dpad enters its body, reaches
	# Stop, and A ends the run; B closes the guide with the game going again.
	add_executable(test_app_guide tests/app/guide.cpp ${PAGE_TEST_SOURCES}
		${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
		${IMGUI_DIR}/backends/imgui_impl_null.cpp)
	target_include_directories(test_app_guide PRIVATE src tests ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	target_compile_definitions(test_app_guide PRIVATE "IMGUI_USER_CONFIG=\"app/imgui_test_config.h\"")
	target_link_libraries(test_app_guide PRIVATE chevoz_machine SDL3::SDL3-static)
	add_test(NAME app_guide COMMAND test_app_guide ${CMAKE_CURRENT_BINARY_DIR})
	# The video viewers' panels (#262) on ImGui's null backends, ImGui built with the tests' asserts: every tab drawn,
	# a table's dots as runs, the table on top found by a dot, and a click on the bank choosing the table that drew it.
	add_executable(test_app_video tests/app/video.cpp src/app/ui_video.cpp src/app/ui_theme.cpp ${FONTS_CPP}
		${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
		${IMGUI_DIR}/backends/imgui_impl_null.cpp)
	target_include_directories(test_app_video PRIVATE src tests ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	target_compile_definitions(test_app_video PRIVATE "IMGUI_USER_CONFIG=\"app/imgui_test_config.h\"")
	target_link_libraries(test_app_video PRIVATE chevoz_machine SDL3::SDL3-static)
	add_test(NAME app_video COMMAND test_app_video)
	# The "Debugger" panel (#92) on a running CoreThread and ImGui's null backends: its actions and what it shows.
	add_executable(test_app_debug_panel tests/app/debug_panel.cpp src/app/ui_debug.cpp src/app/core_thread.cpp
		src/app/state_slots.cpp src/app/log_file.cpp src/app/pad_input.cpp src/app/settings.cpp src/headless/replay.cpp
		src/headless/frame_io.cpp ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
		${IMGUI_DIR}/imgui_widgets.cpp ${IMGUI_DIR}/backends/imgui_impl_null.cpp)
	target_include_directories(test_app_debug_panel PRIVATE src tests ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	target_compile_definitions(test_app_debug_panel PRIVATE "IMGUI_USER_CONFIG=\"app/imgui_test_config.h\"")
	target_link_libraries(test_app_debug_panel PRIVATE chevoz_machine SDL3::SDL3-static)
	add_test(NAME app_debug_panel COMMAND test_app_debug_panel ${CMAKE_CURRENT_BINARY_DIR})
	# The "Machine" panel (ui_dev.cpp) on ImGui's null backends: the rate and the sound queued ahead beside it (#143),
	# with no sound device and with SDL's dummy one.
	add_executable(test_app_dev_panel tests/app/dev_panel.cpp src/app/ui_dev.cpp src/app/ui_video.cpp src/app/ui_debug.cpp
		src/app/ui_heaps.cpp src/app/ui_theme.cpp src/app/core_thread.cpp src/app/state_slots.cpp src/app/log_file.cpp
		src/app/pad_input.cpp src/app/settings.cpp src/headless/replay.cpp src/headless/frame_io.cpp ${FONTS_CPP}
		${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp ${IMGUI_DIR}/imgui_widgets.cpp
		${IMGUI_DIR}/backends/imgui_impl_null.cpp)
	target_include_directories(test_app_dev_panel PRIVATE src tests ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	target_compile_definitions(test_app_dev_panel PRIVATE "IMGUI_USER_CONFIG=\"app/imgui_test_config.h\"")
	target_link_libraries(test_app_dev_panel PRIVATE chevoz_machine SDL3::SDL3-static)
	add_test(NAME app_dev_panel COMMAND test_app_dev_panel ${CMAKE_CURRENT_BINARY_DIR})
	add_executable(test_app_heaps_panel tests/app/heaps_panel.cpp src/app/ui_heaps.cpp src/app/core_thread.cpp
		src/app/state_slots.cpp src/app/log_file.cpp src/app/pad_input.cpp src/app/settings.cpp src/headless/replay.cpp
		src/headless/frame_io.cpp ${IMGUI_DIR}/imgui.cpp ${IMGUI_DIR}/imgui_draw.cpp ${IMGUI_DIR}/imgui_tables.cpp
		${IMGUI_DIR}/imgui_widgets.cpp ${IMGUI_DIR}/backends/imgui_impl_null.cpp)
	target_include_directories(test_app_heaps_panel PRIVATE src tests ${IMGUI_DIR} ${IMGUI_DIR}/backends)
	target_compile_definitions(test_app_heaps_panel PRIVATE "IMGUI_USER_CONFIG=\"app/imgui_test_config.h\"")
	target_link_libraries(test_app_heaps_panel PRIVATE chevoz_machine SDL3::SDL3-static)
	add_test(NAME app_heaps_panel COMMAND test_app_heaps_panel ${CMAKE_CURRENT_BINARY_DIR})
endif()

# The CD block's conformance cases (#208), written from spec/cdblock, against the high-level block: the failures are
# exactly those of conformance_known.txt, each with its item of spec/cdblock/native.md.
add_executable(test_cd_conformance tests/cd/conformance.cpp)
target_link_libraries(test_cd_conformance PRIVATE chevoz_core)
add_test(NAME cd_conformance COMMAND test_cd_conformance ${CMAKE_CURRENT_SOURCE_DIR}/tests/cd/conformance.cases
	${CMAKE_CURRENT_SOURCE_DIR}/tests/cd/conformance_known.txt)
# Every section of spec/cdblock's command files has a case, or says why not.
if(Python3_Interpreter_FOUND)
	add_test(NAME cd_conformance_sections COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tools/cdblock_sections.py)
endif()

# chevoz as a libretro core (#93): the same machine behind libretro.h (third_party/libretro, MIT), for RetroArch and
# the frontends built on libretro. chevoz_libretro.dll, .so or .dylib, with its .info beside it: libretro's names take
# no "lib" prefix.
option(CHEVOZ_LIBRETRO "Build chevoz_libretro, the libretro core" ON)
if(CHEVOZ_LIBRETRO)
	include(cmake/libretro.cmake)
endif()
