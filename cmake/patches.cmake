# Name:         patches.cmake
# Description:  Applies chevoz's patches to pinned submodules at configure (#293), on copies in the build folder (#294):
#               the submodule stays at its upstream commit in git and untouched in the checkout, the change lives as a
#               .patch file in our tree, and the build compiles the patched copy in place of the original. git apply and
#               cmake -E run on every platform, so the build needs no bash or PowerShell.
# Version:      0.2.0
# Created:      18-12-2026
# Modified:     18-12-2026 (0.2.0: the patches go on copies in the build folder, not in the submodules' checkouts, #294)
# Author:       Sebastian Toyos
#
# Why copies in the build folder (#294). 0.1.0 applied the patches inside the submodules' checkouts, so after any
# configure of chevoz with its window `git status` showed ` M emu/third_party/SDL` and ` M emu/third_party/imgui`: round
# sdk01-r14's join refused that tree, and a Windows checkout copied to Linux (CRLF, already patched) failed git apply's
# check as "no longer applies". The other ways were weighed:
# - Telling git to ignore the submodules' changes (`ignore = dirty` in .gitmodules) hides the change instead of not
#   making it: a clone's checkout still differs from its pinned commit, and an edit made by hand would be hidden too.
# - Exporting a submodule's whole tree into the build folder (git archive) copies SDL's tree into every build folder
#   and needs the submodule's git metadata, which a copied or unpacked tree may lack.
# - A copy of only the files a patch touches is small, needs no git metadata (the working tree's file is read), and
#   the rest of the submodule compiles from where it is, so its licence files stay beside the code they speak for
#   (tools/package/emu_licenses.py leaves the build folder's files out, and finds the same licences as before).
#
# chevoz_patch_copies(<source dir> <copy dir> <out var> <patch>...): copies each file the patches touch from the source
# dir to the copy dir, at the same relative path, and applies the patches to the copies, in order. <out var> gets the
# relative paths. The copy is made again at every configure in a work folder and moved over the last one only where it
# differs (cmake -E copy_if_different), so a configure that changes nothing rebuilds nothing.
# - The file is copied as the working tree has it, and git apply runs with core.autocrlf=input, so it reads CRLF as LF
#   and writes LF: a Windows checkout (core.autocrlf) has CRLF and the patches are LF, as git stores both (measured
#   18-12-2026: the imgui patch's check fails on a CRLF copy with core.autocrlf=false and passes with input, which
#   writes the patched copy LF). CMake's file(WRITE) can't do it: it writes CRLF on Windows.
# - A file that already holds the patch (a checkout patched by 0.1.0) is taken as it is, with a warning that says how
#   to put the checkout back: the build is the same.
# - A patch that neither applies nor is in (the submodule moved, or its file was edited) stops the configure and names
#   the patch: the build never goes on without it.
# - git apply runs with GIT_CEILING_DIRECTORIES at the work folder's parent: a build folder inside this repository
#   would otherwise make git take the patch's paths as the repository's and skip them without an error. A copy a patch
#   was applied to that still equals its original stops the configure, so a skip that gets past that is still seen.
#
# chevoz_compile_patched(<target> <source dir> <copy dir> <file>...): the target compiles each file's copy in place of
# the original, which must be one of its sources; a file the target doesn't compile (SDL's Direct3D 12 backend off
# Windows) is said and left out. The copy gets the original's folder as an include folder, so its quoted includes
# ("D3D12_Blit.h", "../SDL_sysgpu.h") find what they found beside the original.

function(_chevoz_patch_git out_result out_error dir)
	# git apply on a folder that is no repository's, whatever folder holds it, CRLF read as LF (see the file's header).
	get_filename_component(ceiling ${dir} DIRECTORY)
	execute_process(COMMAND ${CMAKE_COMMAND} -E env GIT_CEILING_DIRECTORIES=${ceiling}
			${GIT_EXECUTABLE} -c core.autocrlf=input apply ${ARGN}
		WORKING_DIRECTORY ${dir} RESULT_VARIABLE result ERROR_VARIABLE error OUTPUT_QUIET)
	set(${out_result} ${result} PARENT_SCOPE)
	set(${out_error} "${error}" PARENT_SCOPE)
endfunction()

function(chevoz_patch_copies dir copy out)
	find_package(Git REQUIRED)
	set(work ${copy}.work)
	file(REMOVE_RECURSE ${work})
	file(MAKE_DIRECTORY ${work})
	set(files "")
	set(index 0)
	foreach(patch ${ARGN})
		math(EXPR index "${index} + 1")
		set(touches_${index} "")
		set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${patch})
		file(STRINGS ${patch} targets REGEX "^\\+\\+\\+ ")
		foreach(line ${targets})
			if(NOT line MATCHES "^\\+\\+\\+ b/(.+)$")
				get_filename_component(name ${patch} NAME)
				message(FATAL_ERROR "Patch ${name}: '${line}' is no file of ${dir}; only changes to existing files are applied")
			endif()
			set(rel ${CMAKE_MATCH_1})
			list(APPEND touches_${index} ${rel})
			if(rel IN_LIST files)
				continue()
			endif()
			if(NOT EXISTS ${dir}/${rel})
				message(FATAL_ERROR "Patch ${patch} changes ${rel}, which ${dir} lacks (is the submodule checked out?)")
			endif()
			set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${dir}/${rel})
			execute_process(COMMAND ${CMAKE_COMMAND} -E copy ${dir}/${rel} ${work}/${rel} RESULT_VARIABLE copied)
			if(NOT copied EQUAL 0)
				message(FATAL_ERROR "Copying ${dir}/${rel} to ${work}/${rel} failed")
			endif()
			list(APPEND files ${rel})
		endforeach()
	endforeach()
	set(changed "")
	set(index 0)
	foreach(patch ${ARGN})
		math(EXPR index "${index} + 1")
		get_filename_component(name ${patch} NAME)
		_chevoz_patch_git(applied why ${work} --reverse --check ${patch})
		if(applied EQUAL 0)
			message(WARNING "Patch ${name}: ${dir}'s checkout already holds it (patched in place by an older configure);"
				" the build takes it as it is. `git -C ${dir} checkout -- .` puts the checkout back at its commit.")
			continue()
		endif()
		_chevoz_patch_git(fits why ${work} --check ${patch})
		if(NOT fits EQUAL 0)
			message(FATAL_ERROR "Patch ${name} no longer applies to ${dir}: ${why}"
				"It was made for the submodule's pinned commit; a moved submodule needs the patch made again (${patch}).")
		endif()
		_chevoz_patch_git(done why ${work} ${patch})
		if(NOT done EQUAL 0)
			message(FATAL_ERROR "Patch ${name} could not be applied to a copy of ${dir}: ${why}")
		endif()
		list(APPEND changed ${touches_${index}})
		message(STATUS "Patch ${name}: applied to a copy of ${dir}'s files in ${copy}")
	endforeach()
	foreach(rel ${files})
		file(READ ${dir}/${rel} original)
		string(REPLACE "\r\n" "\n" original "${original}")
		file(READ ${work}/${rel} patched)
		string(REPLACE "\r\n" "\n" patched "${patched}")
		if(rel IN_LIST changed AND patched STREQUAL original)
			message(FATAL_ERROR "The patched copy of ${dir}/${rel} equals the original: git apply changed nothing")
		endif()
		execute_process(COMMAND ${CMAKE_COMMAND} -E copy_if_different ${work}/${rel} ${copy}/${rel}
			RESULT_VARIABLE copied)
		if(NOT copied EQUAL 0)
			message(FATAL_ERROR "Copying ${work}/${rel} to ${copy}/${rel} failed")
		endif()
	endforeach()
	file(REMOVE_RECURSE ${work})
	set(${out} ${files} PARENT_SCOPE)
endfunction()

function(chevoz_compile_patched target dir copy)
	get_target_property(sources ${target} SOURCES)
	get_target_property(target_dir ${target} SOURCE_DIR)
	foreach(rel ${ARGN})
		cmake_path(SET original NORMALIZE ${dir}/${rel})
		set(found -1)
		set(index 0)
		foreach(source ${sources})
			if(NOT source MATCHES "\\$<")
				cmake_path(ABSOLUTE_PATH source BASE_DIRECTORY ${target_dir} NORMALIZE OUTPUT_VARIABLE absolute)
				if(absolute STREQUAL original)
					set(found ${index})
					break()
				endif()
			endif()
			math(EXPR index "${index} + 1")
		endforeach()
		if(found EQUAL -1)
			message(STATUS "Patched ${rel}: ${target} doesn't compile it in this build; its copy is left out")
			continue()
		endif()
		list(REMOVE_AT sources ${found})
		list(INSERT sources ${found} ${copy}/${rel})
		get_filename_component(original_dir ${original} DIRECTORY)
		set_source_files_properties(${copy}/${rel} TARGET_DIRECTORY ${target}
			PROPERTIES INCLUDE_DIRECTORIES ${original_dir})
		message(STATUS "Patched ${rel}: ${target} compiles ${copy}/${rel}")
	endforeach()
	set_property(TARGET ${target} PROPERTY SOURCES ${sources})
endfunction()
