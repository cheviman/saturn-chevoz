/**
 *    Name:         imgui_test_config.h
 *    Description:  Dear ImGui's configuration for the interface tests (#264): an assertion of ImGui's fails the
 *                  test in every build type (IM_ASSERT is assert(), which a Release build drops), so a page that
 *                  leaves a stack unbalanced or an ID clashing stops the test instead of passing.
 *    Version:      0.1.0
 *    Created:      29-11-2026
 *    Modified:     29-11-2026
 *    Author:       Sebastian Toyos
 */
#pragma once

#include <cstdio>
#include <cstdlib>

#define IM_ASSERT(_EXPR) do { if(!(_EXPR)) { std::fprintf(stderr, "ImGui assertion: %s (%s:%d)\n", #_EXPR, __FILE__, __LINE__); std::abort(); } } while(0)
