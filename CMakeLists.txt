# Name:         CMakeLists.txt
# Description:  The native debugging emulator: the core as a library, its tests.
# Version:      0.1.0
# Created:      16-11-2026
# Modified:     16-11-2026
# Author:       Sebastian Toyos

cmake_minimum_required(VERSION 3.20)
project(saturn_emu LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

if(MSVC)
	add_compile_options(/W4 /permissive- /utf-8)
else()
	add_compile_options(-Wall -Wextra)
endif()

# The core: no platform dependencies, so the headless runs and the tests build anywhere.
add_library(saturn_core
	src/sh2/sh2.cpp
)
target_include_directories(saturn_core PUBLIC src)

enable_testing()

# The SH-2 against htmlsaturn's oracle (the reference pseudocode, exported to a case file).
add_executable(test_sh2_oracle tests/sh2/oracle.cpp)
target_link_libraries(test_sh2_oracle PRIVATE saturn_core)
add_test(NAME sh2_oracle COMMAND test_sh2_oracle ${CMAKE_CURRENT_SOURCE_DIR}/tests/sh2/oracle-cases.txt)

# The SH-2 against htmlsaturn's SH-2 on every opcode. The case file is generated (48 MB, not in the
# repo): node tests/sh2/export-differential.mjs <htmlsaturn> build/sh2-differential.txt
add_executable(test_sh2_differential tests/sh2/differential.cpp)
target_link_libraries(test_sh2_differential PRIVATE saturn_core)
if(EXISTS ${CMAKE_CURRENT_BINARY_DIR}/sh2-differential.txt)
	add_test(NAME sh2_differential COMMAND test_sh2_differential ${CMAKE_CURRENT_BINARY_DIR}/sh2-differential.txt)
endif()
