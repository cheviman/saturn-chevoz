/**
 *    Name:         gpu_watch.cpp
 *    Description:  Whether chevoz's GPU device was lost (#887), asked of the Direct3D 12 device SDL_GPU made, before a
 *                  frame is drawn: SDL 3.4.20 has no such query and crashes drawing on a lost device.
 *    Version:      0.1.1
 *    Created:      18-12-2026
 *    Modified:     18-12-2026 (0.1.1: the WARP adapter's device too), 18-12-2026
 *    Author:       Sebastian Toyos
 */
#include "app/gpu_watch.h"

#include <SDL3/SDL.h>

#ifdef _WIN32
#include <windows.h>
#include <d3d12.h>
#include <dxgi1_6.h>

#include <cstdio>
#include <cstring>
#endif

#ifdef _WIN32
// The first adapter in the order asked for: SDL_GPU's Direct3D 12 backend takes adapter 0 too (D3D12_CreateDevice).
#define WATCH_ADAPTER_INDEX 0
// The feature level SDL_GPU's Direct3D 12 backend asks for (D3D_FEATURE_LEVEL_CHOICE): no more, so the call returns the
// device SDL made instead of failing for a level SDL's device doesn't have.
#define WATCH_FEATURE_LEVEL D3D_FEATURE_LEVEL_11_0
// An HRESULT as text: "0x" and eight hex digits, and the terminator.
#define HRESULT_TEXT        16
// FormatMessage's text for an HRESULT: longer ones are cut, as SDL's own D3D12_INTERNAL_SetError cuts them.
#define MESSAGE_TEXT        512
#endif

namespace saturn
{
namespace app
{
#ifndef _WIN32
	GpuWatch::~GpuWatch() = default;

	bool GpuWatch::attach(SDL_GPUDevice* device, std::string& why)
	{
		(void)device;
		why = "only Direct3D 12's device can be asked";
		return false;
	}

	bool GpuWatch::lost(std::string& reason) const
	{
		(void)reason;
		return false;
	}

	void GpuWatch::release()
	{
	}

#if CHEVOZ_DEV_LAYER
	bool GpuWatch::remove(std::string& why)
	{
		why = "only Direct3D 12 on Windows has RemoveDevice";
		return false;
	}
#endif
#else
	typedef HRESULT (WINAPI* CreateFactoryFn)(REFIID, void**);

	static std::string hresultText(HRESULT result)
	{
		char code[HRESULT_TEXT];
		std::snprintf(code, sizeof(code), "0x%08lX", (unsigned long)result);
		char message[MESSAGE_TEXT];
		DWORD length = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_IGNORE_INSERTS, nullptr, (DWORD)result, 0,
			message, sizeof(message), nullptr);
		while(length > 0 && (message[length - 1] == '\r' || message[length - 1] == '\n' || message[length - 1] == ' ')) length--;
		return length == 0 ? std::string(code) : std::string(message, length) + " (" + code + ")";
	}

	template<typename T> static void releaseCom(T*& pointer)
	{
		if(pointer != nullptr)
		{
			pointer->Release();
			pointer = nullptr;
		}
	}

	// An adapter's name as SDL records it (SDL_PROP_GPU_DEVICE_NAME_STRING: the description, UTF-8).
	static std::string adapterName(IDXGIAdapter1* adapter, HRESULT& result)
	{
		DXGI_ADAPTER_DESC1 desc = {};
		result = adapter->GetDesc1(&desc);
		if(FAILED(result)) return std::string();
		char* text = SDL_iconv_wchar_utf8(desc.Description);
		const std::string name = text ? text : "?";
		SDL_free(text);
		return name;
	}

	// SDL's device, taken as SDL took it: the first adapter by high performance from a DXGI factory (SDL_GPU's
	// D3D12_CreateDevice, when low power isn't preferred, as chevoz never asks), and D3D12CreateDevice on it, which
	// returns the device the process already has for that adapter: Direct3D 12 keeps one device per adapter
	// (Microsoft's D3D12CreateDevice documentation). The adapter's name must be the one SDL recorded, or the device would
	// be another's; the software adapter (WARP) is the other one chevoz's SDL takes. The DLLs are loaded by name, as
	// SDL loads them, so chevoz's import table doesn't change; they stay loaded, since SDL uses them.
	static ID3D12Device* takeDevice(const char* sdlName, std::string& why)
	{
		HMODULE dxgi = LoadLibraryW(L"dxgi.dll");
		HMODULE d3d12 = LoadLibraryW(L"d3d12.dll");
		if(dxgi == nullptr || d3d12 == nullptr)
		{
			why = "no dxgi.dll or d3d12.dll";
			return nullptr;
		}
		CreateFactoryFn createFactory = (CreateFactoryFn)(void*)GetProcAddress(dxgi, "CreateDXGIFactory1");
		PFN_D3D12_CREATE_DEVICE createDevice = (PFN_D3D12_CREATE_DEVICE)(void*)GetProcAddress(d3d12, "D3D12CreateDevice");
		if(createFactory == nullptr || createDevice == nullptr)
		{
			why = "no CreateDXGIFactory1 or D3D12CreateDevice";
			return nullptr;
		}

		IDXGIFactory1* factory = nullptr;
		IDXGIFactory6* factory6 = nullptr;
		IDXGIAdapter1* adapter = nullptr;
		ID3D12Device* device = nullptr;
		HRESULT result = createFactory(__uuidof(IDXGIFactory1), (void**)&factory);
		if(SUCCEEDED(result))
		{
			if(SUCCEEDED(factory->QueryInterface(__uuidof(IDXGIFactory6), (void**)&factory6)))
				result = factory6->EnumAdapterByGpuPreference(WATCH_ADAPTER_INDEX, DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE,
					__uuidof(IDXGIAdapter1), (void**)&adapter);
			else
				result = factory->EnumAdapters1(WATCH_ADAPTER_INDEX, &adapter);
		}
		// The first adapter, or Direct3D 12's software one (WARP) when SDL named that: chevoz's SDL patch takes it on
		// request (third_party/patches/SDL, #887).
		std::string name = SUCCEEDED(result) ? adapterName(adapter, result) : std::string();
		if(SUCCEEDED(result) && (sdlName == nullptr || name != sdlName))
		{
			IDXGIFactory4* factory4 = nullptr;
			IDXGIAdapter1* warp = nullptr;
			std::string warpName;
			HRESULT warpResult = factory->QueryInterface(__uuidof(IDXGIFactory4), (void**)&factory4);
			if(SUCCEEDED(warpResult)) warpResult = factory4->EnumWarpAdapter(__uuidof(IDXGIAdapter1), (void**)&warp);
			if(SUCCEEDED(warpResult)) warpName = adapterName(warp, warpResult);
			if(SUCCEEDED(warpResult) && sdlName != nullptr && warpName == sdlName)
			{
				releaseCom(adapter);
				adapter = warp;
				warp = nullptr;
				name = warpName;
			}
			releaseCom(warp);
			releaseCom(factory4);
		}
		if(FAILED(result)) why = "no adapter: " + hresultText(result);
		else if(sdlName == nullptr || name != sdlName)
			why = "the first adapter is " + name + ", the software one isn't either; SDL's is " + (sdlName ? sdlName : "?");
		else
		{
			result = createDevice(adapter, WATCH_FEATURE_LEVEL, __uuidof(ID3D12Device), (void**)&device);
			if(FAILED(result))
			{
				why = "D3D12CreateDevice: " + hresultText(result);
				device = nullptr;
			}
		}
		releaseCom(adapter);
		releaseCom(factory6);
		releaseCom(factory);
		return device;
	}

	GpuWatch::~GpuWatch()
	{
		release();
	}

	bool GpuWatch::attach(SDL_GPUDevice* device, std::string& why)
	{
		release();
		const char* driver = SDL_GetGPUDeviceDriver(device);
		if(driver == nullptr || std::strcmp(driver, "direct3d12") != 0)
		{
			why = std::string("the driver is ") + (driver ? driver : "?") + ", not direct3d12";
			return false;
		}
		const char* name = SDL_GetStringProperty(SDL_GetGPUDeviceProperties(device), SDL_PROP_GPU_DEVICE_NAME_STRING, nullptr);
		d3d12Device = takeDevice(name, why);
		return d3d12Device != nullptr;
	}

	bool GpuWatch::lost(std::string& reason) const
	{
		if(d3d12Device == nullptr) return false;
		// S_OK while the device works; the removal's reason after (DXGI_ERROR_DEVICE_HUNG in the Sandbox, #887).
		const HRESULT result = static_cast<ID3D12Device*>(d3d12Device)->GetDeviceRemovedReason();
		if(SUCCEEDED(result)) return false;
		reason = "Direct3D 12: " + hresultText(result);
		return true;
	}

	void GpuWatch::release()
	{
		ID3D12Device* device = static_cast<ID3D12Device*>(d3d12Device);
		releaseCom(device);
		d3d12Device = nullptr;
	}

#if CHEVOZ_DEV_LAYER
	bool GpuWatch::remove(std::string& why)
	{
		if(d3d12Device == nullptr)
		{
			why = "no Direct3D 12 device taken";
			return false;
		}
		ID3D12Device5* device5 = nullptr;
		const HRESULT result = static_cast<ID3D12Device*>(d3d12Device)->QueryInterface(__uuidof(ID3D12Device5), (void**)&device5);
		if(FAILED(result))
		{
			why = "no ID3D12Device5: " + hresultText(result);
			return false;
		}
		// RemoveDevice only marks the device removed; GetDeviceRemovedReason failing is what shows it took.
		device5->RemoveDevice();
		const bool removed = FAILED(device5->GetDeviceRemovedReason());
		releaseCom(device5);
		if(!removed) why = "the device still answers after RemoveDevice";
		return removed;
	}
#endif
#endif
}
}
