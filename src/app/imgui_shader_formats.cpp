/**
 *    Name:         imgui_shader_formats.cpp
 *    Description:  The shader formats Dear ImGui's SDL_GPU backend sees on macOS: MSL alone, so it compiles its MSL
 *                  source and doesn't load its metallib blobs, which need macOS 14 (#279).
 *    Version:      0.1.0
 *    Created:      15-12-2026
 *    Modified:     15-12-2026
 *    Author:       Sebastian Toyos
 */
#include <SDL3/SDL_gpu.h>

// The backend (third_party/imgui/backends/imgui_impl_sdlgpu3.cpp, v1.93.1-docking, and ImGui's docking branch on
// 15-12-2026 the same) takes its metallib shaders whenever SDL_GetGPUShaderFormats has METALLIB, and its own comment
// says those need macOS 14 while its MSL source runs from 10.14. SDL's Metal backend always answers MSL | METALLIB
// (SDL_gpu_metal.m sets shader_formats to both, whatever the device was created with), so on Monterey, the oldest
// macOS the package runs on (cheviman/saturn-fullset#19), the pipeline wasn't made and the first draw crashed in
// METAL_DrawIndexedPrimitives (the Intel Mac on the bench, 15-12-2026). emu/CMakeLists.txt compiles only the
// backend's file with SDL_GetGPUShaderFormats renamed to this function; nothing else of ImGui or chevoz goes through
// it. MSL on every macOS costs one compile of two small shaders at start.
extern "C" SDL_GPUShaderFormat chevoz_imgui_shader_formats(SDL_GPUDevice* device)
{
	return SDL_GetGPUShaderFormats(device) & ~SDL_GPU_SHADERFORMAT_METALLIB;
}
