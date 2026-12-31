# Name:         CMakeLists.txt
# Description:  Our firmware for the CD block's SH-1 (#180), written from spec/cdblock: the logic built natively for
#               the host tests, and the 64 KB ROM image built with sh2eb-elf-gcc -m1 when the toolchain is there
#               (CHEVOZ_SH_GCC, found by the root file).
# Version:      0.1.1
# Created:      26-12-2026
# Modified:     31-12-2026 (0.1.1: #380, the standby time and the disc check's 20 s limit)
# Author:       Sebastian Toyos

set(CDFW_LOGIC core.c buffer.c commands.c transfer.c drive.c play.c auth.c files.c)

# The firmware's logic on the host, with the fake hardware layer, beside the high-level CD block command by command.
add_executable(test_cdfw_compare tests/compare.cpp tests/fake_hal.c ${CDFW_LOGIC})
target_link_libraries(test_cdfw_compare PRIVATE chevoz_core)
add_test(NAME cdfw_compare COMMAND test_cdfw_compare)
# The standby time and the disc check's 20 s limit, with the fake hardware's tick.
add_executable(test_cdfw_timers tests/timers.c tests/fake_hal.c ${CDFW_LOGIC})
add_test(NAME cdfw_timers COMMAND test_cdfw_timers)
# The sector's interrupt against the code outside it that reads the two slots it swaps.
add_executable(test_cdfw_intake tests/intake.c tests/fake_hal.c ${CDFW_LOGIC})
add_test(NAME cdfw_intake COMMAND test_cdfw_intake)

find_program(CHEVOZ_SH_OBJDUMP sh2eb-elf-objdump HINTS ${SATURN_TOOLCHAIN}/bin NO_DEFAULT_PATH)
if(NOT (CHEVOZ_SH_GCC AND CHEVOZ_SH_OBJCOPY AND CHEVOZ_SH_OBJDUMP AND CHEVOZ_SH_AS))
	message(STATUS "sh2eb-elf-gcc or binutils not in ${SATURN_TOOLCHAIN}/bin: the CD block firmware image is not built")
	return()
endif()

set(_sources ${CMAKE_CURRENT_SOURCE_DIR}/sh1/start.s)
foreach(_file sh1/main.c sh1/hal_sh1.c sh1/mem.c ${CDFW_LOGIC})
	list(APPEND _sources ${CMAKE_CURRENT_SOURCE_DIR}/${_file})
endforeach()
set(_script ${CMAKE_CURRENT_SOURCE_DIR}/sh1/cdblock.ld)

# <name>.elf and <name>.bin for the CPU <isa> (-m1; -m2 is the control of the image's check).
function(cdfw_image name isa)
	set(_out ${CMAKE_CURRENT_BINARY_DIR}/${name})
	add_custom_command(OUTPUT ${_out}.bin ${_out}.elf
		COMMAND ${CHEVOZ_SH_GCC} ${isa} -O2 -Wall -Wextra -Werror -ffreestanding -fno-jump-tables -fno-builtin
			-fno-tree-loop-distribute-patterns -nostdlib -T ${_script} -o ${_out}.elf ${_sources} -lgcc
		COMMAND ${CHEVOZ_SH_OBJCOPY} -O binary --gap-fill 0xff --pad-to 0x10000 -R .bss ${_out}.elf ${_out}.bin
		DEPENDS ${_sources} ${_script} ${CMAKE_CURRENT_SOURCE_DIR}/cdfw.h ${CMAKE_CURRENT_SOURCE_DIR}/hal.h
		COMMENT "Building the CD block firmware image ${name} (${isa})")
	add_custom_target(${name}_image ALL DEPENDS ${_out}.bin)
endfunction()
cdfw_image(cdblock_fw -m1)
cdfw_image(cdblock_fw_sh2 -m2)

set(_check ${CMAKE_COMMAND} -DOBJDUMP=${CHEVOZ_SH_OBJDUMP} -DAS=${CHEVOZ_SH_AS})
add_test(NAME cdfw_image COMMAND ${_check} -DELF=${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.elf
	-DBIN=${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin -DOUT=${CMAKE_CURRENT_BINARY_DIR}/check_sh1
	-P ${CMAKE_CURRENT_SOURCE_DIR}/tests/image_check.cmake)
add_test(NAME cdfw_image_control COMMAND ${_check} -DELF=${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw_sh2.elf
	-DBIN=${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw_sh2.bin -DOUT=${CMAKE_CURRENT_BINARY_DIR}/check_sh2
	-DEXPECT_REFUSED=1 -P ${CMAKE_CURRENT_SOURCE_DIR}/tests/image_check.cmake)

# The image on the SH-1 board in the native (#179): the host reads the signature and gets its answers.
add_executable(test_cdfw_board tests/board.cpp)
target_link_libraries(test_cdfw_board PRIVATE chevoz_core)
add_dependencies(test_cdfw_board cdblock_fw_image)
add_test(NAME cdfw_board COMMAND test_cdfw_board ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin)
# The image reading a disc on the board: the check, a play, the file system, the tray.
add_executable(test_cdfw_board_disc tests/board_disc.cpp)
target_link_libraries(test_cdfw_board_disc PRIVATE chevoz_core)
add_dependencies(test_cdfw_board_disc cdblock_fw_image)
add_test(NAME cdfw_board_disc COMMAND test_cdfw_board_disc ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin)
# Play, files and the disc check, the same steps on the high-level block and on the image on the board.
add_executable(test_cdfw_compare_disc tests/compare_disc.cpp)
target_link_libraries(test_cdfw_compare_disc PRIVATE chevoz_core)
add_test(NAME cdfw_compare_disc COMMAND test_cdfw_compare_disc ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin)
# A data play's end with the drive's times, and the link's bytes in time; in the slow configuration, the seek swept
# over two sector periods.
add_executable(test_cdfw_play_end tests/play_end.cpp)
target_link_libraries(test_cdfw_play_end PRIVATE cdblock)
add_dependencies(test_cdfw_play_end cdblock_fw_image)
add_test(NAME cdfw_play_end COMMAND test_cdfw_play_end ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin)
set_tests_properties(cdfw_play_end PROPERTIES TIMEOUT 600)
add_test(NAME cdfw_play_end_sweep COMMAND test_cdfw_play_end ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin sweep
	CONFIGURATIONS slow)
set_tests_properties(cdfw_play_end_sweep PROPERTIES LABELS slow TIMEOUT 3600)
# The conformance cases on the board (tests/cd/conformance.cases), failing exactly as the firmware's known list: a
# short set here, in two halves so that neither nears a minute on a loaded machine, and all of them (10 to 20
# minutes) with `ctest -C slow -L slow`.
set(CDFW_CASES ${PROJECT_SOURCE_DIR}/tests/cd/conformance.cases)
set(CDFW_KNOWN ${PROJECT_SOURCE_DIR}/tests/cd/conformance_known_firmware.txt)
function(cdfw_conformance_test name)
	set(only)
	foreach(case ${ARGN})
		list(APPEND only --only ${case})
	endforeach()
	add_test(NAME ${name} COMMAND test_cd_conformance ${CDFW_CASES} ${CDFW_KNOWN}
		--firmware ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin ${only})
	set_tests_properties(${name} PROPERTIES TIMEOUT 600)
endfunction()
cdfw_conformance_test(cdfw_conformance_drive report-seek-shows-the-target report-stopped-has-no-position report-tray-open-has-no-position toc-data-disc toc-audio-disc get-connection play-data-into-the-audio-pregap subcode-q-in-a-pregap seek-then-toc-loses-the-seek report-no-disc toc-no-disc play-with-no-disc)
cdfw_conformance_test(cdfw_conformance_state init-standby-time flags-tray-by-hand-efls-after-dchg fs-second-command-replaces-the-first auth-header-without-ring)
add_test(NAME cdfw_conformance_all COMMAND test_cd_conformance ${CDFW_CASES} ${CDFW_KNOWN}
	--firmware ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin CONFIGURATIONS slow)
set_tests_properties(cdfw_conformance_all PROPERTIES LABELS slow TIMEOUT 3600)
# #320 on the board: the debugger's cd_drive against the firmware's periodic reports.
if(Python3_Interpreter_FOUND)
	add_test(NAME debug_cd_drive_board COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tests/debug/cd_drive.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-cd-drive-board-test
		--firmware ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin)
endif()
