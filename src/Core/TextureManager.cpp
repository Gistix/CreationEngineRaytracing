#include "TextureManager.h"
#include "Renderer.h"
#include "Utils/DXVKInterop.h"

TextureReference::TextureReference(nvrhi::TextureHandle texture, DescriptorTableManager* descriptorTableManager) :
	texture(texture)
{
	descriptorHandle = eastl::make_shared<DescriptorHandle>(descriptorTableManager->CreateDescriptorHandle(nvrhi::BindingSetItem::Texture_SRV(0, texture)));
	size = Renderer::GetSingleton()->GetDevice()->getTextureMemoryRequirements(texture).size;
}

TextureManager::TextureManager()
{
	auto device = Renderer::GetSingleton()->GetDevice();

	// Texture bindless descriptor table
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_TEXTURES_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::Texture_SRV(4).setSize(UINT_MAX)
		};

		m_TextureDescriptors = eastl::make_unique<BindlessTableManager>(device, bindlessLayoutDesc, true);
	}

	// Cubemap bindless descriptor table (space6)
	{
		nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
		bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
		bindlessLayoutDesc.firstSlot = 0;
		bindlessLayoutDesc.maxCapacity = Constants::NUM_CUBEMAPS_MAX;
		bindlessLayoutDesc.registerSpaces = {
			nvrhi::BindingLayoutItem::Texture_SRV(7).setSize(UINT_MAX)
		};

		m_CubemapDescriptors = eastl::make_unique<BindlessTableManager>(device, bindlessLayoutDesc, true);
	}
}

uint64_t TextureManager::GetFakeDoubledVRAMUsage()
{
	std::scoped_lock lock(m_TexturesMutex);
	uint64_t vramUsage = 0;

	for (const auto& [key, texture]: m_Textures)
	{
		if (texture)
			vramUsage += texture->size;
	}

	{
		std::scoped_lock queueLock(m_ReleaseQueue->mutex);
		for (const auto& pending : m_ReleaseQueue->textures) {
			if (pending.texture)
				vramUsage += pending.texture->size;
		}
	}

	return vramUsage;
}

void TextureManager::ReleaseTexture(RE::BSGraphics::Texture* texture)
{
	if (!texture)
		return;

	ReleaseTexture(reinterpret_cast<ID3D11Resource*>(texture->texture));
}

// Queued, not freed: the entry (our reference to the resource and its bindless slot) lives until the GPU
// finishes every frame submitted before ProcessPendingReleases picks it up.
void TextureManager::ReleaseTexture(ID3D11Resource* d3d11Resource)
{
	if (!d3d11Resource)
		return;

	eastl::unique_ptr<TextureReference> released;
	{
		std::scoped_lock lock(m_TexturesMutex);
		auto it = m_Textures.find(d3d11Resource);
		if (it == m_Textures.end())
			return;

		released = eastl::move(it->second);
		m_Textures.erase(it);
	}

	std::scoped_lock lock(m_ReleaseQueue->mutex);
	m_ReleaseQueue->textures.push_back({ eastl::move(released), UINT64_MAX });
}

void TextureManager::ProcessPendingReleases(uint64_t completedFence, uint64_t lastSubmittedFence)
{
	eastl::vector<eastl::unique_ptr<TextureReference>> released;
	{
		std::scoped_lock lock(m_ReleaseQueue->mutex);
		auto& pending = m_ReleaseQueue->textures;
		pending.erase(eastl::remove_if(pending.begin(), pending.end(), [&](PendingRelease& entry) {
			if (entry.fence == UINT64_MAX)
				entry.fence = lastSubmittedFence;
			if (entry.fence > completedFence)
				return false;
			released.push_back(eastl::move(entry.texture));
			return true;
		}), pending.end());
	}
}

eastl::shared_ptr<DescriptorHandle> TextureManager::GetDescriptor(RE::BSGraphics::Texture* texture, TextureType textureType)
{
	return GetDescriptor(reinterpret_cast<ID3D11Resource*>(texture->texture), textureType);
}

eastl::shared_ptr<DescriptorHandle> TextureManager::GetDescriptor(ID3D11Resource* d3d11Resource, TextureType textureType)
{
	if (!d3d11Resource)
		return nullptr;

	{
		std::scoped_lock lock(m_TexturesMutex);
		if (auto refIt = m_Textures.find(d3d11Resource); refIt != m_Textures.end())
			return refIt->second->descriptorHandle;
	}

	nvrhi::TextureHandle textureHandle = nullptr;

	if (Renderer::GetSingleton()->IsVulkan()) {
		winrt::com_ptr<IDXGIVkInteropSurface> interopSurface;
		HRESULT hr = d3d11Resource->QueryInterface(__uuidof(IDXGIVkInteropSurface), interopSurface.put_void());
		if (FAILED(hr)) {
			logger::error("TextureManager::GetDescriptor - QueryInterface IDXGIVkInteropSurface failed.");
			return nullptr;
		}

		VkImage vkImage = VK_NULL_HANDLE;
		VkImageLayout vkLayout = VK_IMAGE_LAYOUT_UNDEFINED;
		VkImageCreateInfo createInfo{ VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO };

		hr = interopSurface->GetVulkanImageInfo(&vkImage, &vkLayout, &createInfo);
		if (FAILED(hr) || !vkImage) {
			logger::error("TextureManager::GetDescriptor - GetVulkanImageInfo failed.");
			return nullptr;
		}

		// NVRHI creates the view from this descriptor, so a cubemap view must
		// match the image it wraps: 2D, cube-compatible, exactly 6 layers.
		// Envmap slots can reference non-cube textures, and a cube view over
		// one is invalid; let the caller use its fallback (black cubemap).
		const bool isCubeView =
			createInfo.imageType == VK_IMAGE_TYPE_2D &&
			(createInfo.flags & VK_IMAGE_CREATE_CUBE_COMPATIBLE_BIT) != 0 &&
			createInfo.arrayLayers == 6;

		if (textureType == TextureType::CubeMap && !isCubeView) {
			logger::debug("TextureManager::GetDescriptor - Texture 0x{:08X} is not a 6-layer cubemap (imageType {}, layers {}, flags 0x{:08X}); using fallback.",
				reinterpret_cast<uintptr_t>(d3d11Resource),
				static_cast<int>(createInfo.imageType),
				createInfo.arrayLayers,
				static_cast<uint32_t>(createInfo.flags));
			return nullptr;
		}

		auto format = Renderer::GetFormat(createInfo.format);

		if (format == nvrhi::Format::UNKNOWN) {
			logger::warn("TextureManager::GetDescriptor - Unmapped VK format: {}, falling back to D3D11 format.", magic_enum::enum_name(createInfo.format));

			auto d3d11Texture = reinterpret_cast<ID3D11Texture2D*>(d3d11Resource);
			D3D11_TEXTURE2D_DESC desc11{};
			d3d11Texture->GetDesc(&desc11);
			format = Renderer::GetFormat(desc11.Format);
		
			if (format == nvrhi::Format::UNKNOWN) {
				logger::error("TextureManager::GetDescriptor - Unmapped D3D11 format: {}", magic_enum::enum_name(desc11.Format));
				return nullptr;
			}
		}

		auto textureDesc = nvrhi::TextureDesc()
			.setWidth(createInfo.extent.width)
			.setHeight(createInfo.extent.height)
			.setDepth(createInfo.extent.depth)
			.setMipLevels(createInfo.mipLevels)
			.setArraySize(createInfo.arrayLayers)
			.setDimension(textureType == TextureType::CubeMap ? nvrhi::TextureDimension::TextureCube : nvrhi::TextureDimension::Texture2D)
			.setFormat(format)
			.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
			.setDebugName(std::format("Shared Vulkan Texture 0x{:08X}", reinterpret_cast<uintptr_t>(d3d11Resource)).c_str());

		textureHandle = Renderer::GetSingleton()->GetDevice()->createHandleForNativeTexture(nvrhi::ObjectTypes::VK_Image, nvrhi::Object(vkImage), textureDesc);
		if (!textureHandle) {
			logger::error("TextureManager::GetDescriptor - Failed to create handle for native Vulkan texture.");
			return nullptr;
		}
	} else {
		// Share texture from DX11 to DX12
		auto d3d11Texture = reinterpret_cast<ID3D11Texture2D*>(d3d11Resource);

		winrt::com_ptr<IDXGIResource> dxgiResource;
		HRESULT hr = d3d11Texture->QueryInterface(IID_PPV_ARGS(&dxgiResource));

		if (FAILED(hr)) {
			logger::error("{} - Failed to query interface.", __FUNCTION__);
			return nullptr;
		}

		HANDLE sharedHandle = nullptr;
		hr = dxgiResource->GetSharedHandle(&sharedHandle);

		if (FAILED(hr) || !sharedHandle) {
			D3D11_TEXTURE2D_DESC desc;
			d3d11Texture->GetDesc(&desc);

			logger::debug("TextureManager::GetDescriptor - Failed to get shared handle - [{}, {}] Format: {}", desc.Width, desc.Height, magic_enum::enum_name(desc.Format));
			return nullptr;
		}

		auto* d3d12Device = Renderer::GetSingleton()->GetNativeD3D12Device();

		// OpenSharedHandle returns an owned COM reference. Keep it in a com_ptr until
		// the NVRHI wrapper takes its own reference, otherwise the opened reference
		// outlives the TextureReference cache entry.
		winrt::com_ptr<ID3D12Resource> openedSharedResource;

		hr = d3d12Device->OpenSharedHandle(sharedHandle, IID_PPV_ARGS(openedSharedResource.put()));

		if (FAILED(hr)) {
			logger::error("TextureManager::GetDescriptor - Failed to open shared handle.");
			return nullptr;
		}

		auto d3d12Resource = openedSharedResource.get();
		if (!d3d12Resource) {
			logger::error("TextureManager::GetDescriptor - Failed to acquire DX12 texture.");
			return nullptr;
		}

		openedSharedResource->SetName(std::format(L"Shared Texture 0x{:08X}", reinterpret_cast<uintptr_t>(d3d11Resource)).c_str());

		// Create NVRHI handle for native texture
		D3D12_RESOURCE_DESC nativeTexDesc = d3d12Resource->GetDesc();

		auto format = Renderer::GetFormat(nativeTexDesc.Format);
		if (format == nvrhi::Format::UNKNOWN) {
			logger::error("TextureManager::GetDescriptor - Unmapped format {}", magic_enum::enum_name(nativeTexDesc.Format));
			return nullptr;
		}

		auto& textureDesc = nvrhi::TextureDesc()
			.setWidth(static_cast<uint32_t>(nativeTexDesc.Width))
			.setHeight(nativeTexDesc.Height)
			.setMipLevels(nativeTexDesc.MipLevels)
			.setFormat(format)
			.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
			.setDebugName("Shared Texture [?]");

		textureHandle = Renderer::GetSingleton()->GetDevice()->createHandleForNativeTexture(nvrhi::ObjectTypes::D3D12_Resource, nvrhi::Object(d3d12Resource), textureDesc);
	}

	{
		std::scoped_lock lock(m_TexturesMutex);
		auto [it, emplaced] = m_Textures.try_emplace(d3d11Resource, nullptr);

		// Another thread shared the same resource between our lookup and here; use its entry and drop our handle.
		if (!emplaced) {
			if (it->second)
				return it->second->descriptorHandle;

			logger::error("TextureManager::GetDescriptor - TextureReference emplace failed.");
			return nullptr;
		}

		if (textureType == TextureType::Standard)		
			it->second = eastl::make_unique<TextureReference>(textureHandle, m_TextureDescriptors->m_DescriptorTable.get());
		else
			it->second = eastl::make_unique<TextureReference>(textureHandle, m_CubemapDescriptors->m_DescriptorTable.get());

		it->second->sourceTexture.copy_from(d3d11Resource);

		return it->second->descriptorHandle;
	}
}
