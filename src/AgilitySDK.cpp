#include <Windows.h>
#include <d3d12.h>
#include <filesystem>
#include <winrt/base.h>
#include "AgilitySDK.h"
#include "Util.h"

namespace AgilitySDK
{
	namespace
	{
		// Has to match the D3D12Core.dll we ship
		constexpr UINT kSDKVersion = 619;

		winrt::com_ptr<ID3D12DeviceFactory> CreateFactory()
		{
			// The path is passed as UTF-8, the game folder can have any characters in it
			std::error_code error;
			const auto sdkDirectory = std::filesystem::absolute(PLUGIN_FOLDER_W L"/", error).make_preferred();
			if (error) {
				logger::error("Agility SDK: Could not resolve the plugin folder ({})", error.value());
				return nullptr;
			}
			const auto sdkPath = sdkDirectory.u8string();

			HMODULE d3d12 = GetModuleHandleW(L"d3d12.dll");
			const auto getInterface = d3d12 ? reinterpret_cast<PFN_D3D12_GET_INTERFACE>(GetProcAddress(d3d12, "D3D12GetInterface")) : nullptr;
			if (!getInterface) {
				logger::error("Agility SDK: d3d12.dll does not export D3D12GetInterface, this Windows version does not support it");
				return nullptr;
			}

			winrt::com_ptr<ID3D12SDKConfiguration1> sdkConfig;
			HRESULT hr = getInterface(CLSID_D3D12SDKConfiguration, IID_PPV_ARGS(sdkConfig.put()));
			if (FAILED(hr)) {
				logger::error("Agility SDK: Getting ID3D12SDKConfiguration1 failed with HR: 0x{:08X}", static_cast<uint32_t>(hr));
				return nullptr;
			}

			winrt::com_ptr<ID3D12DeviceFactory> factory;
			hr = sdkConfig->CreateDeviceFactory(kSDKVersion, reinterpret_cast<const char*>(sdkPath.c_str()), IID_PPV_ARGS(factory.put()));
			if (FAILED(hr)) {
				logger::error("Agility SDK: CreateDeviceFactory({}) failed with HR: 0x{:08X}", kSDKVersion, static_cast<uint32_t>(hr));
				return nullptr;
			}
			return factory;
		}
	}

	HRESULT CreateDevice(IDXGIAdapter* a_adapter, D3D_FEATURE_LEVEL a_featureLevel, REFIID a_riid, void** a_device)
	{
		// A device factory loads our D3D12Core.dll for this device alone. SetSDKVersion would change the whole
		// process and only works in Windows Developer Mode.
		if (const auto factory = CreateFactory()) {
			HRESULT hr = factory->CreateDevice(a_adapter, a_featureLevel, a_riid, a_device);
			if (SUCCEEDED(hr)) {
				logger::info("Agility SDK: Created the D3D12 device with the bundled runtime (v{})", kSDKVersion);
				return hr;
			}
			logger::error("Agility SDK: Creating the D3D12 device with the bundled runtime failed with HR: 0x{:08X}", static_cast<uint32_t>(hr));
		}

		logger::warn("Agility SDK: Falling back to the default D3D12 runtime");
		return D3D12CreateDevice(a_adapter, a_featureLevel, a_riid, a_device);
	}
}
