# Name:         sh1_isa.cmake
# Description:  cdblock_sh1_isa (#464): sh2eb-elf-as -isa=sh refuses each SH-2-only instruction of sh2_only.s,
#               assembled one line at a time, and -isa=sh2 takes each (the control: the line itself is good code).
#               This refusal is how an SH-1 firmware image is checked to hold SH-1 code only (docs/decisions.md, #9).
# Version:      0.1.0
# Created:      05-12-2026
# Modified:     05-12-2026
# Author:       Sebastian Toyos
#
# Usage: cmake -DAS=<sh2eb-elf-as> -DSOURCE=<sh2_only.s> -DOUT=<folder> -P sh1_isa.cmake

file(STRINGS "${SOURCE}" _lines REGEX "^\t[a-z]")
list(LENGTH _lines _count)
if(_count EQUAL 0)
	message(FATAL_ERROR "FAIL no instruction lines in ${SOURCE}")
endif()
file(MAKE_DIRECTORY "${OUT}")
set(_fail 0)
set(_n 0)
foreach(_line IN LISTS _lines)
	math(EXPR _n "${_n} + 1")
	set(_file "${OUT}/line${_n}.s")
	file(WRITE "${_file}" "${_line}\n")
	execute_process(COMMAND "${AS}" -isa=sh -o "${OUT}/line${_n}-sh.o" "${_file}"
		RESULT_VARIABLE _sh OUTPUT_QUIET ERROR_VARIABLE _sh_err)
	execute_process(COMMAND "${AS}" -isa=sh2 -o "${OUT}/line${_n}-sh2.o" "${_file}"
		RESULT_VARIABLE _sh2 OUTPUT_QUIET ERROR_VARIABLE _sh2_err)
	string(STRIP "${_line}" _shown)
	if("${_sh}" STREQUAL "0")
		message("FAIL -isa=sh took '${_shown}'")
		set(_fail 1)
	elseif(NOT _sh_err MATCHES "not valid for this cpu variant")
		message("FAIL -isa=sh refused '${_shown}' for another reason: ${_sh_err}")
		set(_fail 1)
	else()
		message("ok   -isa=sh refuses '${_shown}'")
	endif()
	if(NOT "${_sh2}" STREQUAL "0")
		message("FAIL control: -isa=sh2 refused '${_shown}': ${_sh2} ${_sh2_err}")
		set(_fail 1)
	else()
		message("ok   control: -isa=sh2 takes '${_shown}'")
	endif()
endforeach()
if(_fail)
	message(FATAL_ERROR "FAIL")
endif()
message("PASS")
