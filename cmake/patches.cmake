# Name:         patches.cmake
# Description:  Applies chevoz's patches to a pinned submodule at configure (#887): the submodule stays at its upstream
#               commit in git, and the change lives as a .patch file in our tree. git apply runs on every platform, so
#               the build needs no bash or PowerShell.
# Version:      0.1.0
# Created:      18-12-2026
# Modified:     18-12-2026
# Author:       Sebastian Toyos
#
# chevoz_apply_patches(<source dir> <patch>...): each patch, in order, is applied to the source dir unless it already
# is. A patch is in when its reverse applies (git apply --reverse --check), so a second configure changes nothing. A
# patch that neither applies nor is in (the submodule moved, or its file was edited) stops the configure and names the
# patch: the build never goes on without it.

function(chevoz_apply_patches dir)
	find_package(Git REQUIRED)
	foreach(patch ${ARGN})
		get_filename_component(name ${patch} NAME)
		execute_process(COMMAND ${GIT_EXECUTABLE} apply --reverse --check ${patch}
			WORKING_DIRECTORY ${dir} RESULT_VARIABLE applied OUTPUT_QUIET ERROR_QUIET)
		if(applied EQUAL 0)
			message(STATUS "Patch ${name}: already in ${dir}")
			continue()
		endif()
		execute_process(COMMAND ${GIT_EXECUTABLE} apply --check ${patch}
			WORKING_DIRECTORY ${dir} RESULT_VARIABLE fits ERROR_VARIABLE why)
		if(NOT fits EQUAL 0)
			message(FATAL_ERROR "Patch ${name} no longer applies to ${dir}: ${why}"
				"It was made for the submodule's pinned commit; a moved submodule needs the patch made again (${patch}).")
		endif()
		execute_process(COMMAND ${GIT_EXECUTABLE} apply ${patch}
			WORKING_DIRECTORY ${dir} RESULT_VARIABLE done ERROR_VARIABLE why)
		if(NOT done EQUAL 0)
			message(FATAL_ERROR "Patch ${name} could not be applied to ${dir}: ${why}")
		endif()
		message(STATUS "Patch ${name}: applied to ${dir}")
	endforeach()
endfunction()
