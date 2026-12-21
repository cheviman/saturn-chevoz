# Name:         sources_stamp.cmake
# Description:  A build folder's sources stamp (#736, #748): every file its programs were compiled from, with its
#               SHA-256, written after they are built, and the check of that stamp against a tree. It says whether
#               the host tools an SDK build runs (satasset, satdisc, ...) or the native emulator its checks run were
#               built from the tree they are used with: a fresh worktree's tools from an older tree turned a .bdf font
#               into "unknown image type" (#736), an emulator from an older tree failed clocks.py 6 of 28 (#748).
# Version:      0.2.0
# Created:      13-12-2026
# Modified:     16-12-2026 (0.2.0: a single target's own link writes its stamp too, so a build of chevoz_headless alone leaves a current one, #836)
# Author:       Sebastian Toyos
#
# Three uses of this file:
#
#   include() it and call, anywhere in a CMakeLists.txt,
#       saturn_sources_stamp(<file name> ROOT <tree's root> TARGETS <target>... [VALUES <key>=<value>...])
#     At the end of that folder's configure it lists what the targets compile, and an ALL target writes the stamp
#     beside the first target's file once every target is built. VALUES are facts that are no file but go into the
#     programs (janus's SDK version, #737), checked the same way.
#
#   cmake -DSTAMP_WRITE=<stamp> -DINPUTS=<list> -DROOT=<root> -P sources_stamp.cmake
#     That target's step: hashes the files the list names and writes the stamp, only when its text changes.
#
#   saturn_sources_stamp_check(<stamp> <root> <result variable> [<key>=<value>...]) after include(), or
#   cmake -DSTAMP_CHECK=<stamp> -DROOT=<root> [-DEXPECT=<key>=<value>] -P sources_stamp.cmake
#     Compares the stamp with the tree at <root>: the result is empty when every file has its hash and every value
#     expected is the stamp's, else what differs; <result variable>_FILES are the files it read, for
#     CMAKE_CONFIGURE_DEPENDS. In script mode a stamp that differs ends with an error (exit 1).
#
# The stamp is text, one fact a line, paths from <root> with '/':
#     # a comment
#     value <key>=<value>
#     <64 hexadecimal digits of SHA-256>  <path>
# sdk/tests/sources_stamp.py reads the same format for the native's stamp (#748).
#
# What a target compiles: its sources, the sources of the object libraries it takes ($<TARGET_OBJECTS:x>) and of the
# libraries it links, recursively; every header (and file a source can include) in the folders those sources are in;
# everything under each include folder; the CMakeLists.txt of each target's folder, which holds its options. Imported
# targets and libraries named without a target (m, shell32, Threads::Threads) are the system's and not stamped. A
# file the build generates (under its binary folder) is not a source of the tree and is left out; a source outside
# <root> stops the configure, since no tree can be checked for it.

# Only in script mode: in a CMakeLists.txt that includes this file it would reset the includer's policies.
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
	cmake_minimum_required(VERSION 3.20)
endif()

# The extensions of the files a source can include besides its own folder's sources: C and C++ headers and the
# included tables.
set(_SATURN_STAMP_HEADERS *.h *.hh *.hpp *.hxx *.inc *.inl *.def)

# ============================================================================
#   WRITE (script mode, the build's step)
# ============================================================================
function(_saturn_stamp_write stamp inputs root)
	file(STRINGS "${inputs}" lines ENCODING UTF-8)
	set(text "# Sources stamp (tools/cmake/sources_stamp.cmake, #736, #748): the files these programs were built from.\n")
	foreach(line IN LISTS lines)
		if(line MATCHES "^value (.+)$")
			string(APPEND text "value ${CMAKE_MATCH_1}\n")
		elseif(line MATCHES "^file (.+)$")
			set(path "${CMAKE_MATCH_1}")
			if(NOT EXISTS "${root}/${path}")
				message(FATAL_ERROR "sources stamp: ${root}/${path} is gone since the configure: configure again")
			endif()
			file(SHA256 "${root}/${path}" hash)
			string(APPEND text "${hash}  ${path}\n")
		endif()
	endforeach()
	_saturn_stamp_put("${stamp}" "${text}")
endfunction()

# A text file with LF line ends on every platform (CMake 4.0's file(WRITE) writes CRLF on Windows, measured
# 13-12-2026), written only when its text changes, so a build that changed nothing leaves its time alone.
# file(CONFIGURE) does both; @ONLY with the whole text in one variable, substituted once, leaves the text's own '@'
# and '${' alone. It ends the file with a line end of its own: the text's last one goes.
function(_saturn_stamp_put file text)
	string(REGEX REPLACE "\n$" "" text "${text}")
	file(CONFIGURE OUTPUT "${file}" CONTENT "@text@" @ONLY NEWLINE_STYLE UNIX)
endfunction()

# ============================================================================
#   CHECK
# ============================================================================
function(saturn_sources_stamp_check stamp root result)
	set(read_files "${stamp}")
	if(NOT EXISTS "${stamp}")
		set(${result} "${stamp}: not there (built before #736 and #748, or not by this tree's CMakeLists.txt)" PARENT_SCOPE)
		set(${result}_FILES "" PARENT_SCOPE)
		return()
	endif()
	file(STRINGS "${stamp}" lines ENCODING UTF-8)
	set(problems "")
	set(count 0)
	set(seen_values "")
	foreach(line IN LISTS lines)
		if(line MATCHES "^([0-9a-f]+)  (.+)$")
			set(want "${CMAKE_MATCH_1}")
			set(path "${CMAKE_MATCH_2}")
			string(LENGTH "${want}" digits)
			if(NOT digits EQUAL 64)
				list(APPEND problems "a line this file doesn't write: '${line}'")
				continue()
			endif()
			math(EXPR count "${count} + 1")
			list(APPEND read_files "${root}/${path}")
			if(NOT EXISTS "${root}/${path}")
				list(APPEND problems "${path} is not in this tree")
			else()
				file(SHA256 "${root}/${path}" got)
				if(NOT got STREQUAL want)
					list(APPEND problems "${path} differs")
				endif()
			endif()
		elseif(line MATCHES "^value ([^=]+)=(.*)$")
			list(APPEND seen_values "${CMAKE_MATCH_1}")
			set(stamp_value_${CMAKE_MATCH_1} "${CMAKE_MATCH_2}")
		elseif(NOT line MATCHES "^#" AND NOT line STREQUAL "")
			list(APPEND problems "a line this file doesn't write: '${line}'")
		endif()
	endforeach()
	if(count EQUAL 0)
		list(APPEND problems "no file in it")
	endif()
	foreach(expected IN LISTS ARGN)
		if(NOT expected MATCHES "^([^=]+)=(.*)$")
			message(FATAL_ERROR "saturn_sources_stamp_check: '${expected}' is not <key>=<value>")
		endif()
		if(NOT CMAKE_MATCH_1 IN_LIST seen_values)
			list(APPEND problems "no value ${CMAKE_MATCH_1} in it (this tree's is ${CMAKE_MATCH_2})")
		elseif(NOT stamp_value_${CMAKE_MATCH_1} STREQUAL CMAKE_MATCH_2)
			list(APPEND problems "${CMAKE_MATCH_1} is ${stamp_value_${CMAKE_MATCH_1}} in it, ${CMAKE_MATCH_2} in this tree")
		endif()
	endforeach()
	# The first few say which; the count says how many.
	list(LENGTH problems n)
	if(n GREATER 0)
		list(SUBLIST problems 0 5 shown)
		list(JOIN shown "; " text)
		if(n GREATER 5)
			string(APPEND text "; and ${n} in all")
		endif()
		set(${result} "${stamp}: ${text}" PARENT_SCOPE)
	else()
		set(${result} "" PARENT_SCOPE)
	endif()
	set(${result}_FILES "${read_files}" PARENT_SCOPE)
endfunction()

# ============================================================================
#   LIST (configure)
# ============================================================================
function(_saturn_stamp_walk target root)
	get_property(seen GLOBAL PROPERTY _saturn_stamp_seen)
	if(target IN_LIST seen)
		return()
	endif()
	set_property(GLOBAL APPEND PROPERTY _saturn_stamp_seen "${target}")
	if(NOT TARGET "${target}")
		return()
	endif()
	get_target_property(aliased "${target}" ALIASED_TARGET)
	if(aliased)
		_saturn_stamp_walk("${aliased}" "${root}")
		return()
	endif()
	get_target_property(imported "${target}" IMPORTED)
	if(imported)
		return()
	endif()
	get_target_property(type "${target}" TYPE)
	get_target_property(dir "${target}" SOURCE_DIR)
	set_property(GLOBAL APPEND PROPERTY _saturn_stamp_files "${dir}/CMakeLists.txt")

	set(includes "")
	set(libraries "")
	foreach(property INTERFACE_INCLUDE_DIRECTORIES INTERFACE_LINK_LIBRARIES)
		get_target_property(values "${target}" ${property})
		if(values)
			if(property MATCHES "INCLUDE")
				list(APPEND includes ${values})
			else()
				list(APPEND libraries ${values})
			endif()
		endif()
	endforeach()
	if(NOT type STREQUAL "INTERFACE_LIBRARY")
		get_target_property(sources "${target}" SOURCES)
		foreach(source IN LISTS sources)
			if(source MATCHES "^\\$<TARGET_OBJECTS:([^>]+)>$")
				_saturn_stamp_walk("${CMAKE_MATCH_1}" "${root}")
			elseif(source MATCHES "\\$<")
				message(FATAL_ERROR "sources stamp: ${target}'s source '${source}' is a generator expression this "
					"file can't follow (tools/cmake/sources_stamp.cmake)")
			else()
				get_filename_component(file "${source}" ABSOLUTE BASE_DIR "${dir}")
				set_property(GLOBAL APPEND PROPERTY _saturn_stamp_files "${file}")
				get_filename_component(folder "${file}" DIRECTORY)
				set_property(GLOBAL APPEND PROPERTY _saturn_stamp_folders "${folder}")
			endif()
		endforeach()
		foreach(property INCLUDE_DIRECTORIES LINK_LIBRARIES)
			get_target_property(values "${target}" ${property})
			if(values)
				if(property MATCHES "INCLUDE")
					list(APPEND includes ${values})
				else()
					list(APPEND libraries ${values})
				endif()
			endif()
		endforeach()
	endif()
	foreach(folder IN LISTS includes)
		# $<BUILD_INTERFACE:x> is x in this build; $<INSTALL_INTERFACE:x> is an installed copy's, not this build's.
		if(folder MATCHES "^\\$<BUILD_INTERFACE:(.+)>$")
			set(folder "${CMAKE_MATCH_1}")
		elseif(folder MATCHES "^\\$<INSTALL_INTERFACE:")
			continue()
		elseif(folder MATCHES "\\$<")
			message(FATAL_ERROR "sources stamp: ${target}'s include folder '${folder}' is a generator expression this "
				"file can't follow (tools/cmake/sources_stamp.cmake)")
		endif()
		get_filename_component(folder "${folder}" ABSOLUTE BASE_DIR "${dir}")
		set_property(GLOBAL APPEND PROPERTY _saturn_stamp_includes "${folder}")
	endforeach()
	foreach(library IN LISTS libraries)
		# $<LINK_ONLY:x> is how a static library keeps its private ones; "::@(...)" marks where a target_link_libraries
		# from another folder was called, and names nothing.
		if(library MATCHES "^\\$<LINK_ONLY:(.+)>$")
			set(library "${CMAKE_MATCH_1}")
		endif()
		if(library MATCHES "^::@" OR library MATCHES "\\$<")
			continue()
		endif()
		_saturn_stamp_walk("${library}" "${root}")
	endforeach()
endfunction()

function(_saturn_stamp_list name root targets values)
	set_property(GLOBAL PROPERTY _saturn_stamp_seen "")
	set_property(GLOBAL PROPERTY _saturn_stamp_files "")
	set_property(GLOBAL PROPERTY _saturn_stamp_folders "")
	set_property(GLOBAL PROPERTY _saturn_stamp_includes "")
	foreach(target IN LISTS targets)
		if(NOT TARGET "${target}")
			message(FATAL_ERROR "saturn_sources_stamp(${name}): no target ${target}")
		endif()
		_saturn_stamp_walk("${target}" "${root}")
	endforeach()
	get_property(files GLOBAL PROPERTY _saturn_stamp_files)
	get_property(folders GLOBAL PROPERTY _saturn_stamp_folders)
	get_property(includes GLOBAL PROPERTY _saturn_stamp_includes)
	list(REMOVE_DUPLICATES folders)
	list(REMOVE_DUPLICATES includes)
	foreach(folder IN LISTS folders)
		set(patterns "")
		foreach(pattern IN LISTS _SATURN_STAMP_HEADERS)
			list(APPEND patterns "${folder}/${pattern}")
		endforeach()
		file(GLOB found LIST_DIRECTORIES false ${patterns})
		list(APPEND files ${found})
	endforeach()
	foreach(folder IN LISTS includes)
		file(GLOB_RECURSE found LIST_DIRECTORIES false "${folder}/*")
		list(APPEND files ${found})
	endforeach()

	get_filename_component(root "${root}" ABSOLUTE)
	set(lines "")
	foreach(file IN LISTS files)
		get_filename_component(file "${file}" ABSOLUTE)
		cmake_path(IS_PREFIX CMAKE_BINARY_DIR "${file}" NORMALIZE generated)
		if(generated)
			continue()
		endif()
		cmake_path(IS_PREFIX root "${file}" NORMALIZE inside)
		if(NOT inside)
			# An include folder of the system's is no source of the tree; a source is.
			get_property(sources GLOBAL PROPERTY _saturn_stamp_files)
			if(file IN_LIST sources)
				message(FATAL_ERROR "saturn_sources_stamp(${name}): ${file} is outside ${root}: no tree can be checked for it")
			endif()
			continue()
		endif()
		file(RELATIVE_PATH path "${root}" "${file}")
		list(APPEND lines "file ${path}")
	endforeach()
	list(REMOVE_DUPLICATES lines)
	list(SORT lines)
	set(text "")
	foreach(value IN LISTS values)
		string(APPEND text "value ${value}\n")
	endforeach()
	foreach(line IN LISTS lines)
		string(APPEND text "${line}\n")
	endforeach()
	set(inputs "${CMAKE_CURRENT_BINARY_DIR}/${name}.inputs")
	_saturn_stamp_put("${inputs}" "${text}")

	# After every build of the targets: the step hashes the files, which takes a fraction of a second, and rewrites
	# the stamp only if it changed. It runs every time rather than on the files' dates, so a file changed and then
	# changed back, or a target built alone, can't leave a stamp the folder's programs don't match.
	list(GET targets 0 first)
	string(MAKE_C_IDENTIFIER "${name}" target_name)
	add_custom_target(${target_name}_stamp ALL
		COMMAND "${CMAKE_COMMAND}" "-DSTAMP_WRITE=$<TARGET_FILE_DIR:${first}>/${name}" "-DINPUTS=${inputs}"
			"-DROOT=${root}" -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
		COMMENT "Writing ${name}: the files the programs were built from"
		VERBATIM)
	add_dependencies(${target_name}_stamp ${targets})
	# A build of the target alone (package.py, the PGO steps and the rounds' scripts build chevoz_headless by name) never
	# reaches the ALL target, so the stamp stayed the last full build's and every check warned on a current program
	# (#836). With one target, its own link writes the stamp too. With several, one target's link can't vouch for the
	# others, which may be older: a stamp written then would pass a stale program, so only the ALL target writes it,
	# and a target built alone leaves a stamp that warns, never one that lies.
	#? A file the stamp names that no source of the target includes (a header beside the sources, CMakeLists.txt) can
	#? change without a relink: a build of the target alone then leaves the old stamp, and the check names that file.
	list(LENGTH targets count)
	if(count EQUAL 1)
		add_custom_command(TARGET ${first} POST_BUILD
			COMMAND "${CMAKE_COMMAND}" "-DSTAMP_WRITE=$<TARGET_FILE_DIR:${first}>/${name}" "-DINPUTS=${inputs}"
				"-DROOT=${root}" -P "${CMAKE_CURRENT_FUNCTION_LIST_FILE}"
			COMMENT "Writing ${name}: the files ${first} was built from"
			VERBATIM)
	endif()
endfunction()

macro(saturn_sources_stamp name)
	cmake_parse_arguments(_saturn_stamp "" "ROOT" "TARGETS;VALUES" ${ARGN})
	if(NOT _saturn_stamp_ROOT OR NOT _saturn_stamp_TARGETS)
		message(FATAL_ERROR "saturn_sources_stamp(${name} ROOT <root> TARGETS <target>... [VALUES <key>=<value>...])")
	endif()
	# At the end of the folder's configure, when every source and library of the targets is known. A deferred call's
	# arguments are read when it runs: EVAL writes them in now, as bracket arguments that keep their lists whole.
	cmake_language(EVAL CODE "cmake_language(DEFER CALL _saturn_stamp_list [==[${name}]==] [==[${_saturn_stamp_ROOT}]==]
		[==[${_saturn_stamp_TARGETS}]==] [==[${_saturn_stamp_VALUES}]==])")
endmacro()

# ============================================================================
#   SCRIPT MODE
# ============================================================================
if(CMAKE_SCRIPT_MODE_FILE STREQUAL CMAKE_CURRENT_LIST_FILE)
	if(DEFINED STAMP_WRITE)
		_saturn_stamp_write("${STAMP_WRITE}" "${INPUTS}" "${ROOT}")
	elseif(DEFINED STAMP_CHECK)
		saturn_sources_stamp_check("${STAMP_CHECK}" "${ROOT}" stale ${EXPECT})
		if(stale)
			message(FATAL_ERROR "${stale}")
		endif()
		message(STATUS "${STAMP_CHECK}: every file is this tree's")
	else()
		message(FATAL_ERROR "sources_stamp.cmake: -DSTAMP_WRITE=<stamp> -DINPUTS=<list> -DROOT=<root>, or "
			"-DSTAMP_CHECK=<stamp> -DROOT=<root> [-DEXPECT=<key>=<value>]")
	endif()
endif()
