# Name:         CMakeLists.txt
# Description:  Our firmware for the CD block's SH-1 (#180), written from spec/cdblock: the logic built natively for
#               the host tests, and the 64 KB ROM image built with sh2eb-elf-gcc -m1 when the toolchain is there
#               (CHEVOZ_SH_GCC, found by the root file).
# Version:      0.1.0
# Created:      26-12-2026
# Modified:     26-12-2026
# Author:       Sebastian Toyos

set(CDFW_LOGIC core.c buffer.c commands.c transfer.c drive.c play.c auth.c files.c)

# The firmware's logic on the host, with the fake hardware layer, beside the high-level CD block command by command.
add_executable(test_cdfw_compare tests/compare.cpp tests/fake_hal.c ${CDFW_LOGIC})
target_link_libraries(test_cdfw_compare PRIVATE chevoz_core)
add_test(NAME cdfw_compare COMMAND test_cdfw_compare)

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
# #320 on the board: the debugger's cd_drive against the firmware's periodic reports.
if(Python3_Interpreter_FOUND)
	add_test(NAME debug_cd_drive_board COMMAND Python3::Interpreter ${PROJECT_SOURCE_DIR}/tests/debug/cd_drive.py
		$<TARGET_FILE:chevoz_headless> ${CMAKE_CURRENT_BINARY_DIR}/debug-cd-drive-board-test
		--firmware ${CMAKE_CURRENT_BINARY_DIR}/cdblock_fw.bin)
endif()
