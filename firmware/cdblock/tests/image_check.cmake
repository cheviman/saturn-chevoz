# Name:         image_check.cmake
# Description:  The CD block firmware's image (#180): it fits the SH-1's 64 KB ROM, and its disassembly (literal
#               pools left out) assembles with sh2eb-elf-as -isa=sh, which refuses the SH-2's instructions. With
#               -DEXPECT_REFUSED=1 the image is the control, built for the SH-2: the check must refuse it.
# Version:      0.1.0
# Created:      26-12-2026
# Modified:     26-12-2026
# Author:       Sebastian Toyos
#
# Usage: cmake -DOBJDUMP=<> -DAS=<> -DELF=<> -DBIN=<> -DOUT=<prefix> [-DEXPECT_REFUSED=1] -P image_check.cmake

file(SIZE "${BIN}" _size)
if(_size GREATER 65536)
	message(FATAL_ERROR "FAIL ${BIN} is ${_size} bytes: the ROM is 65536")
endif()
message("ok   the image is ${_size} bytes of 65536")

# Disassembled as SH-2, so the SH-2's instructions show by name.
execute_process(COMMAND "${OBJDUMP}" -d -m sh2 -EB "${ELF}" OUTPUT_VARIABLE _dis RESULT_VARIABLE _r)
if(NOT _r EQUAL 0)
	message(FATAL_ERROR "FAIL objdump: ${_r}")
endif()
file(WRITE "${OUT}.dis" "${_dis}")
file(STRINGS "${OUT}.dis" _lines REGEX "^ *[0-9a-f]+:\t")

# The words the PC-relative loads read are data.
foreach(_line IN LISTS _lines)
	if(_line MATCHES "\tmov\\.([lw])[\t ]+([0-9a-f]+) <")
		set(_width "${CMAKE_MATCH_1}")
		math(EXPR _at "0x${CMAKE_MATCH_2}" OUTPUT_FORMAT HEXADECIMAL)
		set(_pool_${_at} 1)
		if(_width STREQUAL "l")
			math(EXPR _at "${_at} + 2" OUTPUT_FORMAT HEXADECIMAL)
			set(_pool_${_at} 1)
		endif()
	endif()
endforeach()

set(_source "")
set(_count 0)
foreach(_line IN LISTS _lines)
	if(NOT _line MATCHES "^ *([0-9a-f]+):\t[0-9a-f ]+\t(.*)$")
		continue()
	endif()
	set(_text "${CMAKE_MATCH_2}")
	math(EXPR _at "0x${CMAKE_MATCH_1}" OUTPUT_FORMAT HEXADECIMAL)
	if(DEFINED _pool_${_at})
		continue()
	endif()
	string(REGEX REPLACE "[\t ]*!.*$" "" _text "${_text}")
	# Targets become local labels placed where each form reaches them: the check is of the instructions, not of the
	# distances.
	if(_text MATCHES "^mov\\.w[\t ]+[0-9a-f]+ <.*>,(r[0-9]+)$")
		set(_text "mov.w 1f,${CMAKE_MATCH_1}\n\t.word 0,0\n1:\t.word 0")
	elseif(_text MATCHES "^mov\\.l[\t ]+[0-9a-f]+ <.*>,(r[0-9]+)$")
		set(_text "mov.l 1f,${CMAKE_MATCH_1}\n\t.align 2\n\t.long 0\n1:\t.long 0")
	elseif(_text MATCHES "^mova[\t ]+[0-9a-f]+ <.*>,r0$")
		set(_text "mova 1f,r0\n\t.align 2\n\t.long 0\n1:\t.long 0")
	elseif(_text MATCHES "^(b[a-z./]+)[\t ]+[0-9a-f]+ <.*>$")
		set(_text "${CMAKE_MATCH_1} 1f\n\t.word 9,9\n1:")
	endif()
	string(APPEND _source "\t${_text}\n")
	math(EXPR _count "${_count} + 1")
endforeach()
if(_count LESS 100)
	message(FATAL_ERROR "FAIL only ${_count} instructions read from the disassembly")
endif()
file(WRITE "${OUT}.s" "${_source}")
execute_process(COMMAND "${AS}" -isa=sh -o "${OUT}.o" "${OUT}.s" RESULT_VARIABLE _r ERROR_VARIABLE _err)
if(EXPECT_REFUSED)
	if(_r EQUAL 0 OR NOT _err MATCHES "not valid for this cpu variant")
		message(FATAL_ERROR "FAIL control: -isa=sh did not refuse the SH-2 build: ${_r} ${_err}")
	endif()
	message("ok   control: -isa=sh refuses the SH-2 build (${_count} instructions)")
elseif(NOT _r EQUAL 0)
	message(FATAL_ERROR "FAIL -isa=sh refused the image:\n${_err}")
else()
	message("ok   -isa=sh takes all ${_count} instructions")
endif()
