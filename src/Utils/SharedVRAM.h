#pragma once

#include <cstdint>
#include <d3d12.h>
#include <dxgi1_4.h>

// Windows adds a shared allocation to DXGI's CurrentUsage once per device that has it resident, so everything the
// renderer opens from D3D11 is reported twice. This keeps the size of those opens and takes them back out.
namespace SharedVRAM
{
	// Call once for every resource returned by OpenSharedHandle; it stops counting when the resource is destroyed.
	void Track(ID3D12Resource* a_resource);

	uint64_t GetBytes();

	// Only corrects usage at or over the budget: below it nothing reacts to the number, and once over it Windows
	// drops the extra count by itself, which brings usage back below.
	void CorrectUsage(DXGI_QUERY_VIDEO_MEMORY_INFO& a_info);
}
