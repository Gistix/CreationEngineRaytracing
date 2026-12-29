#pragma once

#include <d3d12.h>

namespace AgilitySDK
{
	// Creates a device on the bundled runtime, or on the default one when that fails
	HRESULT CreateDevice(IDXGIAdapter* a_adapter, D3D_FEATURE_LEVEL a_featureLevel, REFIID a_riid, void** a_device);
}
