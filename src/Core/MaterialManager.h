#pragma once

#include "Core/MaterialAllocator.h"
#include "Core/Texture.h"
#include "Core/TextureManager.h"
#include "Core/Material/MaterialBase.h"
#include "Interop/Material/Skyrim/LightingMaterialData.hlsli"
#include "Interop/Material/Skyrim/EnvmapMaterialData.hlsli"
#include "Interop/Material/Skyrim/GlowmapMaterialData.hlsli"
#include "Interop/Material/Skyrim/ParallaxMaterialData.hlsli"
#include "Interop/Material/Skyrim/FacegenMaterialData.hlsli"
#include "Interop/Material/Skyrim/FacegenTintMaterialData.hlsli"
#include "Interop/Material/Skyrim/HairTintMaterialData.hlsli"
#include "Interop/Material/Skyrim/ParallaxOccMaterialData.hlsli"
#include "Interop/Material/Skyrim/EyeMaterialData.hlsli"
#include "Interop/Material/Skyrim/MultiLayerParallaxMaterialData.hlsli"
#include "Interop/Material/Skyrim/LandscapeMaterialData.hlsli"
#include "Interop/Material/Skyrim/LODLandscapeMaterialData.hlsli"
#include "Interop/Material/Skyrim/PBRMaterialData.hlsli"
#include "Interop/Material/Skyrim/PBRLandscapeMaterialData.hlsli"
#include "Interop/Material/Skyrim/EffectMaterialData.hlsli"
#include "Interop/Material/Skyrim/WaterMaterialData.hlsli"
#include "Types/BindlessTable.h"
#include "Types/PBRMaterialInfo.h"

class MaterialManager : public eastl::enable_shared_from_this<MaterialManager>
{
	static constexpr size_t kSizeReference = std::max({
		sizeof(LightingMaterialData),
		sizeof(EnvmapMaterialData),
		sizeof(GlowmapMaterialData),
		sizeof(ParallaxMaterialData),
		sizeof(FacegenMaterialData),
		sizeof(FacegenTintMaterialData),
		sizeof(HairTintMaterialData),
		sizeof(ParallaxOccMaterialData),
		sizeof(EyeMaterialData),
		sizeof(MultiLayerParallaxMaterialData),
		sizeof(LandscapeMaterialData),
		sizeof(LODLandscapeMaterialData),
		sizeof(PBRMaterialData),
		sizeof(PBRLandscapeMaterialData),
		sizeof(EffectMaterialData),
		sizeof(WaterMaterialData)
	});
	static_assert(kSizeReference % 4 == 0, "Material offsets must stay aligned to 4 bytes");

	eastl::unordered_map<RE::BSShaderMaterial*, eastl::weak_ptr<MaterialBase>> m_Material;
	mutable std::mutex m_MaterialMutex;

#if defined(FALLOUT4)
	// Static: the host sets it before the scene graph exists
	static inline std::atomic<PBRMaterialProvider> s_PBRProvider = nullptr;

	static bool GetPBRInfo(RE::BSShaderMaterial* shaderMaterial, PBRMaterialInfo& info);
#endif

	MaterialAllocator m_Slots;

	nvrhi::BufferHandle m_Buffer;
	eastl::unique_ptr<BindlessTable> m_Descriptors;

	void CreateBuffer();
	void BindBuffer();
public:
	MaterialManager();

	inline nvrhi::IBuffer* GetBuffer() const { return m_Buffer; }
	inline auto& GetDescriptors() const { return m_Descriptors; }

	eastl::shared_ptr<MaterialBase> Get(RE::BSShaderProperty* shaderProperty);
	void Release(uint64_t offset, size_t size);

	void Update(MaterialBase* material);
	void Flush(nvrhi::ICommandList* commandList);

	// The game loaded new textures into the material (hooks, any thread)
	void OnTexturesLoaded(RE::BSShaderMaterial* shaderMaterial);

#if defined(FALLOUT4)
	static void SetPBRProvider(PBRMaterialProvider provider) { s_PBRProvider.store(provider, std::memory_order_release); }
#endif

#if defined(SKYRIM)
	static Texture GetTexture(const RE::NiPointer<RE::NiSourceTexture>& niPointer, eastl::shared_ptr<DescriptorHandle> defaultDescHandle, TextureType textureType = TextureType::Standard);
#endif	
	static Texture GetTexture(RE::NiTexture* a_texture, eastl::shared_ptr<DescriptorHandle> defaultDescHandle, TextureType textureType = TextureType::Standard);
};
