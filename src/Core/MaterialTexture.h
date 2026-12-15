#pragma once

#include <PCH.h>

#include "Core/Texture.h"
#include "Core/TextureManager.h"

struct MaterialBase;

struct MaterialTexture
{
	Texture texture;
	RE::NiTexture* sourceTexture = nullptr;

	bool Update(const RE::NiPointer<RE::NiSourceTexture>& a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type = TextureType::Standard);

#if defined(FALLOUT4)
	// D3D11 resource when read; streaming swaps it in place, null while loading
	ID3D11Texture2D* sourceResource = nullptr;

	// Marked dirty when sourceResource is released or still loading
	MaterialBase* owner = nullptr;

	MaterialTexture() = default;
	~MaterialTexture();

	// Registered by address
	MaterialTexture(const MaterialTexture&) = delete;
	MaterialTexture& operator=(const MaterialTexture&) = delete;

	bool Update(MaterialBase* a_owner, RE::NiTexture* a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type = TextureType::Standard);

	// Marks the owners of the textures that read a_resource (any thread)
	static void OnResourceReleased(ID3D11Texture2D* a_resource);

private:
	// Textures by the resource they read
	static inline std::mutex s_RegistryMutex;
	static inline eastl::unordered_map<ID3D11Texture2D*, eastl::fixed_vector<MaterialTexture*, 4>> s_Registry;

	void UnregisterLocked();

public:
#else
	bool Update(RE::NiTexture* a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type = TextureType::Standard);
#endif
};
