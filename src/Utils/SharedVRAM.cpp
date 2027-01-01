#include "SharedVRAM.h"

#include <algorithm>
#include <atomic>

namespace SharedVRAM
{
	static std::atomic_uint64_t s_Bytes{ 0 };

	// Held by the resource as private data, so D3D12 releases it along with the resource
	class Tracker final : public IUnknown
	{
	public:
		explicit Tracker(uint64_t a_size) : m_Size(a_size) { s_Bytes.fetch_add(m_Size, std::memory_order_relaxed); }

		HRESULT STDMETHODCALLTYPE QueryInterface(REFIID a_iid, void** a_object) override
		{
			if (!a_object)
				return E_POINTER;

			if (a_iid != __uuidof(IUnknown)) {
				*a_object = nullptr;
				return E_NOINTERFACE;
			}

			AddRef();
			*a_object = static_cast<IUnknown*>(this);
			return S_OK;
		}

		ULONG STDMETHODCALLTYPE AddRef() override { return ++m_RefCount; }

		ULONG STDMETHODCALLTYPE Release() override
		{
			const ULONG refCount = --m_RefCount;
			if (refCount == 0)
				delete this;
			return refCount;
		}

	private:
		~Tracker() { s_Bytes.fetch_sub(m_Size, std::memory_order_relaxed); }

		uint64_t m_Size;
		std::atomic_ulong m_RefCount{ 1 };
	};

	// {5B0C7E0E-3C0B-4B52-9C55-6E0B5E0F7A31}
	static constexpr GUID TRACKER_GUID = { 0x5b0c7e0e, 0x3c0b, 0x4b52, { 0x9c, 0x55, 0x6e, 0x0b, 0x5e, 0x0f, 0x7a, 0x31 } };

	static uint64_t GetAllocationSize(ID3D12Resource* a_resource)
	{
		const D3D12_RESOURCE_DESC desc = a_resource->GetDesc();

		// D3D12 reports 64 KiB for any small buffer, but the ones D3D11 created only take the pages they need.
		// Large ones are rounded up further, by at most 64 KiB, so this never counts too much.
		if (desc.Dimension == D3D12_RESOURCE_DIMENSION_BUFFER)
			return (desc.Width + 4095) & ~4095ull;

		ID3D12Device* device = nullptr;
		if (FAILED(a_resource->GetDevice(IID_PPV_ARGS(&device))))
			return 0;

		const uint64_t size = device->GetResourceAllocationInfo(0, 1, &desc).SizeInBytes;
		device->Release();

		// UINT64_MAX marks a desc the device rejects
		return size == UINT64_MAX ? 0 : size;
	}

	void Track(ID3D12Resource* a_resource)
	{
		if (!a_resource)
			return;

		const uint64_t size = GetAllocationSize(a_resource);
		if (size == 0)
			return;

		auto* tracker = new Tracker(size);
		a_resource->SetPrivateDataInterface(TRACKER_GUID, tracker);
		tracker->Release();
	}

	uint64_t GetBytes()
	{
		return s_Bytes.load(std::memory_order_relaxed);
	}

	void CorrectUsage(DXGI_QUERY_VIDEO_MEMORY_INFO& a_info)
	{
		if (a_info.CurrentUsage >= a_info.Budget)
			a_info.CurrentUsage -= std::min(a_info.CurrentUsage, GetBytes());
	}
}
