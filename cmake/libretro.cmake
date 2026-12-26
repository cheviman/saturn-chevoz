# Name:         libretro.cmake
# Description:  chevoz_libretro (#93). A shared library on Linux needs position-independent objects, and making the
#               static libraries so would change the headless's and the window's code: there the core links copies of
#               them built for it. Windows's DLLs and macOS, where every object is position-independent, link the same
#               libraries as the programs.
# Version:      0.1.0
# Created:      26-12-2026
# Modified:     26-12-2026
# Author:       Sebastian Toyos

# What the core links, dependencies first.
set(LIBRETRO_LIBRARIES cdblock chevoz_core satdisc_iso satsym_read chdr-static chevoz_machine)

# <name>_pic: the static library <name> built again, position-independent, with the same sources and settings; a
# library it links that has such a copy is linked as the copy.
function(chevoz_pic_copy name)
	get_target_property(dir ${name} SOURCE_DIR)
	get_target_property(sources ${name} SOURCES)
	set(absolute "")
	foreach(source IN LISTS sources)
		get_filename_component(path ${source} ABSOLUTE BASE_DIR ${dir})
		list(APPEND absolute ${path})
	endforeach()
	add_library(${name}_pic STATIC EXCLUDE_FROM_ALL ${absolute})
	foreach(property INCLUDE_DIRECTORIES INTERFACE_INCLUDE_DIRECTORIES COMPILE_DEFINITIONS INTERFACE_COMPILE_DEFINITIONS
			COMPILE_OPTIONS INTERFACE_COMPILE_OPTIONS COMPILE_FEATURES INTERFACE_COMPILE_FEATURES
			C_STANDARD C_STANDARD_REQUIRED C_EXTENSIONS CXX_STANDARD CXX_STANDARD_REQUIRED CXX_EXTENSIONS)
		get_target_property(value ${name} ${property})
		if(NOT value STREQUAL "value-NOTFOUND")
			set_property(TARGET ${name}_pic PROPERTY ${property} "${value}")
		endif()
	endforeach()
	foreach(property LINK_LIBRARIES INTERFACE_LINK_LIBRARIES)
		get_target_property(links ${name} ${property})
		if(links)
			foreach(library IN LISTS LIBRETRO_LIBRARIES)
				string(REGEX REPLACE "(^|;|:)${library}($|;|>)" "\\1${library}_pic\\2" links "${links}")
			endforeach()
			set_property(TARGET ${name}_pic PROPERTY ${property} "${links}")
		endif()
	endforeach()
	set_target_properties(${name}_pic PROPERTIES POSITION_INDEPENDENT_CODE ON
		C_VISIBILITY_PRESET hidden CXX_VISIBILITY_PRESET hidden)
endfunction()

add_library(chevoz_libretro SHARED src/libretro/libretro_core.cpp)
set_target_properties(chevoz_libretro PROPERTIES PREFIX "" CXX_VISIBILITY_PRESET hidden)
target_include_directories(chevoz_libretro PRIVATE src third_party)
if(UNIX AND NOT APPLE)
	foreach(library IN LISTS LIBRETRO_LIBRARIES)
		chevoz_pic_copy(${library})
	endforeach()
	target_link_libraries(chevoz_libretro PRIVATE chevoz_machine_pic)
	# Only libretro's functions are exported: a frontend that has its own zstd or libchdr must not resolve the core's
	# calls to them.
	target_link_options(chevoz_libretro PRIVATE
		"-Wl,--version-script=${CMAKE_CURRENT_SOURCE_DIR}/src/libretro/libretro.map" -Wl,--no-undefined)
	set_target_properties(chevoz_libretro PROPERTIES LINK_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/libretro/libretro.map)
else()
	target_link_libraries(chevoz_libretro PRIVATE chevoz_machine)
	if(APPLE)
		target_link_options(chevoz_libretro PRIVATE "-Wl,-exported_symbol,_retro_*")
	endif()
endif()
configure_file(src/libretro/chevoz_libretro.info ${CMAKE_CURRENT_BINARY_DIR}/chevoz_libretro.info COPYONLY)

# The core driven by a host of our own, which loads it as a frontend does and links nothing of the emulator: 1,200
# frames with the same BIOS, disc and input give chevoz_headless's hashes and sound, with a press moved a frame as the
# control; missing BIOS and bad discs are refused with a message. The disc and the boot ROM are written by the test.
if(Python3_Interpreter_FOUND)
	add_executable(test_libretro_host tests/libretro/host.cpp)
	target_include_directories(test_libretro_host PRIVATE src tests third_party)
	target_link_libraries(test_libretro_host PRIVATE ${CMAKE_DL_LIBS})
	add_dependencies(test_libretro_host chevoz_libretro chevoz_headless)
	add_test(NAME libretro_core COMMAND Python3::Interpreter ${CMAKE_CURRENT_SOURCE_DIR}/tests/libretro/libretro.py
		$<TARGET_FILE:test_libretro_host> $<TARGET_FILE:chevoz_libretro> $<TARGET_FILE:chevoz_headless>
		${CMAKE_CURRENT_BINARY_DIR}/libretro-test ${CMAKE_CURRENT_SOURCE_DIR}/tests/cd/chd_fixture.chd)
endif()
