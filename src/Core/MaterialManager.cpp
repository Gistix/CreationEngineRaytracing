#include "Core/MaterialManager.h"

#if defined(SKYRIM)
#include "Core/Material/Skyrim/LightingMaterial.h"
#include "Core/Material/Skyrim/EnvmapMaterial.h"
#include "Core/Material/Skyrim/GlowmapMaterial.h"
#include "Core/Material/Skyrim/ParallaxMaterial.h"
#include "Core/Material/Skyrim/FacegenMaterial.h"
#include "Core/Material/Skyrim/FacegenTintMaterial.h"
#include "Core/Material/Skyrim/HairTintMaterial.h"
#include "Core/Material/Skyrim/ParallaxOccMaterial.h"
#include "Core/Material/Skyrim/EyeMaterial.h"
#include "Core/Material/Skyrim/MultiLayerParallaxMaterial.h"
#include "Core/Material/Skyrim/LandscapeMaterial.h"
#include "Core/Material/Skyrim/LODLandscapeMaterial.h"
#include "Core/Material/Skyrim/PBRMaterial.h"
#include "Core/Material/Skyrim/PBRLandscapeMaterial.h"
#include "Core/Material/Skyrim/EffectMaterial.h"
#include "Core/Material/Skyrim/WaterMaterial.h"
#include "Core/Material/Skyrim/DistantTreeMaterial.h"
#include "Core/Material/Skyrim/GrassMaterial.h"
#elif defined(FALLOUT4)
#include "Core/Material/Fallout4/LightingMaterial.h"
#include "Core/Material/Fallout4/EnvmapMaterial.h"
#include "Core/Material/Fallout4/GlowmapMaterial.h"
#include "Core/Material/Fallout4/ParallaxMaterial.h"
#include "Core/Material/Fallout4/FacegenMaterial.h"
#include "Core/Material/Fallout4/FacegenTintMaterial.h"
#include "Core/Material/Fallout4/HairTintMaterial.h"
#include "Core/Material/Fallout4/ParallaxOccMaterial.h"
#include "Core/Material/Fallout4/EyeMaterial.h"
#include "Core/Material/Fallout4/MultiLayerParallaxMaterial.h"
#include "Core/Material/Fallout4/LandscapeMaterial.h"
#include "Core/Material/Fallout4/LODLandscapeMaterial.h"
#include "Core/Material/Fallout4/EffectMaterial.h"
#include "Core/Material/Fallout4/WaterMaterial.h"
#include "Core/Material/Fallout4/GrassMaterial.h"
#include "Core/Material/Fallout4/PBRMaterial.h"
#endif
#include "Renderer.h"
#include "Scene.h"
#include "Utils/Adapter.h"

#if defined(SKYRIM)
#include "Types/CommunityShaders/BSLightingShaderMaterialPBR.h"
#include "Types/CommunityShaders/BSLightingShaderMaterialPBRLandscape.h"
#endif

#include <typeinfo>

MaterialManager::MaterialManager()
	: m_Slots(kSizeReference, Constants::MATERIAL_BUFFER_BYTES)
{
	auto device = Renderer::GetSingleton()->GetDevice();

	nvrhi::BindlessLayoutDesc bindlessLayoutDesc;
	bindlessLayoutDesc.visibility = nvrhi::ShaderType::All;
	bindlessLayoutDesc.firstSlot = 0;
	bindlessLayoutDesc.maxCapacity = 1;
	bindlessLayoutDesc.registerSpaces = {
		nvrhi::BindingLayoutItem::RawBuffer_SRV(3)
	};

	m_Descriptors = eastl::make_unique<BindlessTable>(device, bindlessLayoutDesc, true);

	CreateBuffer();
}

void MaterialManager::CreateBuffer()
{
	auto device = Renderer::GetSingleton()->GetDevice();

	auto bufferDesc = nvrhi::BufferDesc()
		.setByteSize(m_Slots.GetCapacity())
		.setCanHaveRawViews(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setDebugName("Material Buffer");

	m_Buffer = device->createBuffer(bufferDesc);

	BindBuffer();
}

void MaterialManager::BindBuffer()
{
	auto device = Renderer::GetSingleton()->GetDevice();
	device->writeDescriptorTable(m_Descriptors->m_DescriptorTable, nvrhi::BindingSetItem::RawBuffer_SRV(0, m_Buffer));
}

void MaterialManager::Release(uint64_t offset, size_t size)
{
	m_Slots.Release(offset, size);
}

eastl::shared_ptr<MaterialBase> MaterialManager::Get(RE::BSShaderProperty* shaderProperty)
{
	using Feature = RE::BSShaderMaterial::Feature;
	using Type = RE::BSShaderMaterial::Type;

	std::scoped_lock lock(m_MaterialMutex);

	eastl::shared_ptr<MaterialBase> material = nullptr;

	bool isEmplaced = false;

	auto shaderMaterial = shaderProperty->material;

	auto it = m_Material.find(shaderMaterial);
	if (it != m_Material.end()) {
		isEmplaced = true;

		material = it->second.lock();

		// A different hash key or class means the original material was released and we're looking at a reused pointer
		if (material && material->IsSource(shaderMaterial))
			return material;
	}

	// The block size depends on the material type, so the block is allocated once the material exists.
	constexpr uint64_t offset = MaterialAllocator::INVALID_OFFSET;

	auto type = shaderMaterial->GetType();
	if (shaderProperty && shaderProperty->GetRTTI() == Constants::rtti::BSGrassShaderProperty.get())
	{
		material = eastl::make_shared<GrassMaterial>(shaderMaterial, offset);
	}
	else if (type == Type::kLighting)
	{
#if defined(SKYRIM)
		if (typeid(*shaderMaterial) == typeid(BSLightingShaderMaterialPBRLandscape))
			material = eastl::make_shared<PBRLandscapeMaterial>(shaderMaterial, offset);
		else if (typeid(*shaderMaterial) == typeid(BSLightingShaderMaterialPBR))
			material = eastl::make_shared<PBRMaterial>(shaderMaterial, offset);
		else
#elif defined(FALLOUT4)
		if (PBRMaterialInfo pbrInfo; GetPBRInfo(shaderMaterial, pbrInfo))
			material = eastl::make_shared<PBRMaterial>(shaderMaterial, offset, pbrInfo);
		else
#endif
		switch (shaderMaterial->GetFeature())
		{
#if defined(SKYRIM)
		case RE::BSShaderMaterial::Feature::kEnvironmentMap:
			material = eastl::make_shared<EnvmapMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kGlowMap:
			material = eastl::make_shared<GlowmapMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kParallax:
			material = eastl::make_shared<ParallaxMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kFaceGen:
			material = eastl::make_shared<FacegenMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kFaceGenRGBTint:
			material = eastl::make_shared<FacegenTintMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kHairTint:
			material = eastl::make_shared<HairTintMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kParallaxOcc:
			material = eastl::make_shared<ParallaxOccMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kMultilayerParallax:
			material = eastl::make_shared<MultiLayerParallaxMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kEye:
			material = eastl::make_shared<EyeMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kMultiTexLand:
		case RE::BSShaderMaterial::Feature::kMultiTexLandLODBlend:
			material = eastl::make_shared<LandscapeMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kLODLand:
		case RE::BSShaderMaterial::Feature::kLODLandNoise:
			material = eastl::make_shared<LODLandscapeMaterial>(shaderMaterial, offset);
			break;
#elif defined(FALLOUT4)
		case RE::BSShaderMaterial::Feature::kEnvmap:
			material = eastl::make_shared<EnvmapMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kGlowmap:
			material = eastl::make_shared<GlowmapMaterial>(shaderMaterial, offset);

			// Main hair BGSMs set glowmap (flow map) and hair; the game picks Glowmap
			if (shaderProperty->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kHairTint))
				material->OverrideFeature(static_cast<uint16_t>(RE::BSShaderMaterial::Feature::kHairTint));
			break;
		case RE::BSShaderMaterial::Feature::kParallax:
			material = eastl::make_shared<ParallaxMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kFace:
			material = eastl::make_shared<FacegenMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kSkinTint:
			material = eastl::make_shared<FacegenTintMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kHairTint:
			material = eastl::make_shared<HairTintMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kParallaxOcc:
			material = eastl::make_shared<ParallaxOccMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kMultiLayerParallax:
			material = eastl::make_shared<MultiLayerParallaxMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kEye:
			material = eastl::make_shared<EyeMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kLandscape:
		case RE::BSShaderMaterial::Feature::kLODLandscapeBlend:
			material = eastl::make_shared<LandscapeMaterial>(shaderMaterial, offset);
			break;
		case RE::BSShaderMaterial::Feature::kLODLandscape:
		case RE::BSShaderMaterial::Feature::kLODLandscapeNoise:
			material = eastl::make_shared<LODLandscapeMaterial>(shaderMaterial, offset);
			break;
#endif
		case RE::BSShaderMaterial::Feature::kDefault:
		case RE::BSShaderMaterial::Feature::kTreeAnim:
		case RE::BSShaderMaterial::Feature::kLODObjectsHD:
#if defined(SKYRIM)
		case RE::BSShaderMaterial::Feature::kMultiIndexTriShapeSnow:
#elif defined(FALLOUT4)
		case RE::BSShaderMaterial::Feature::kMultiIndexSnow:
		case RE::BSShaderMaterial::Feature::kSnow:
		case RE::BSShaderMaterial::Feature::kLODObjects:
#endif
		default:
			material = eastl::make_shared<LightingMaterial>(shaderMaterial, offset);
			break;
		}
	}
	else if (type == Type::kEffect) {
		material = eastl::make_shared<EffectMaterial>(shaderMaterial, offset);
	}
	else if (type == Type::kWater) {
		material = eastl::make_shared<WaterMaterial>(shaderMaterial, offset);
	}
	else {
#if defined(SKYRIM)
		if (shaderProperty->GetRTTI() == Constants::rtti::BSDistantTreeShaderProperty.get()) {
			material = eastl::make_shared<DistantTreeMaterial>(shaderMaterial, offset);
		} else
#endif
			material = eastl::make_shared<MaterialBase>(shaderMaterial, offset);
	}

	const auto allocation = m_Slots.Allocate(material->GetDataSize());

	// Meshes treat a null material as not ready and are skipped.
	if (allocation.offset == MaterialAllocator::INVALID_OFFSET)
		return nullptr;

	material->SetAllocation(allocation.offset, allocation.size);
	material->SetManager(shared_from_this());
	material->SetSourceClass(shaderMaterial);

	if (isEmplaced)
		it->second = material;
	else
		m_Material.emplace(shaderMaterial, material);

	Update(material.get());

	return material;
}

void MaterialManager::OnTexturesLoaded(RE::BSShaderMaterial* shaderMaterial)
{
	std::scoped_lock lock(m_MaterialMutex);

	// A reused address may mark another material; it only re-reads once
	if (auto it = m_Material.find(shaderMaterial); it != m_Material.end()) {
		if (auto material = it->second.lock())
			material->MarkTexturesDirty();
	}
}

#if defined(FALLOUT4)
bool MaterialManager::GetPBRInfo(RE::BSShaderMaterial* shaderMaterial, PBRMaterialInfo& info)
{
	using Feature = RE::BSShaderMaterial::Feature;

	const auto provider = s_PBRProvider.load(std::memory_order_acquire);
	if (!provider)
		return false;

	// Landscape is tagged per layer and keeps its own class
	switch (shaderMaterial->GetFeature()) {
	case Feature::kLandscape:
	case Feature::kLODLandscapeBlend:
	case Feature::kLODLandscape:
	case Feature::kLODLandscapeNoise:
		return false;
	default:
		return provider(shaderMaterial, 0, &info);
	}
}
#endif

void MaterialManager::Update(MaterialBase* material)
{
	const uint64_t offset = material->GetOffset();
	const size_t size = material->GetDataSize();

	if (size > material->GetAllocatedSize()) {
		logger::critical("MaterialManager::Write - material data ({} bytes) exceeds its allocated block ({} bytes)", size, material->GetAllocatedSize());
		return;
	}

	if (offset + size > m_Slots.GetCapacity()) {
		logger::critical("MaterialManager::Write - material data write out of bounds");
		return;
	}

	m_Slots.Write(offset, material->GetData(), size);
}

void MaterialManager::Flush(nvrhi::ICommandList* commandList)
{
	auto dirtyRanges = m_Slots.ConsumeDirtyRanges();

	for (const auto& [offset, size] : dirtyRanges) {
		if (offset + size > m_Buffer->getDesc().byteSize) {
			logger::error("MaterialManager::Flush - Current range {} is greater than buffer size {}.", offset + size, m_Buffer->getDesc().byteSize);
		}

		commandList->writeBuffer(m_Buffer, static_cast<const uint8_t*>(m_Slots.GetMirror()) + offset, size, offset);
	}

	// Shaders read this through the bindless material table, which NVRHI's automatic barriers skip.
	if (!dirtyRanges.empty()) {
		commandList->setBufferState(m_Buffer, nvrhi::ResourceStates::ShaderResource);
		commandList->commitBarriers();
	}
}

#if defined(SKYRIM)
Texture MaterialManager::GetTexture([[maybe_unused]] const RE::NiPointer<RE::NiSourceTexture>& niPointer, eastl::shared_ptr<DescriptorHandle> defaultDescHandle, [[maybe_unused]] TextureType textureType)
{
	if (!niPointer || !niPointer->rendererTexture)
		return Texture(defaultDescHandle, nullptr);

	auto& textureManager = Scene::GetSingleton()->GetSceneGraph()->GetTextureManager();

	if (auto result = textureManager->GetDescriptor(niPointer->rendererTexture, textureType)) {
		auto [width, height] = Util::Adapter::GetTextureDimensions(niPointer->rendererTexture);
		return Texture(result, defaultDescHandle.get(), width, height);
	}

	return Texture(defaultDescHandle, nullptr);
}
#endif

Texture MaterialManager::GetTexture(RE::NiTexture* a_texture, eastl::shared_ptr<DescriptorHandle> defaultDescHandle, TextureType textureType)
{
	if (!a_texture)
		return Texture(defaultDescHandle, nullptr);

	auto* rendererTexture = Util::Adapter::GetRendererTexture(a_texture);
	if (!rendererTexture)
		return Texture(defaultDescHandle, nullptr);

	auto& textureManager = Scene::GetSingleton()->GetSceneGraph()->GetTextureManager();
	if (auto result = textureManager->GetDescriptor(rendererTexture, textureType)) {
		auto [width, height] = Util::Adapter::GetTextureDimensions(rendererTexture);
		return Texture(result, defaultDescHandle.get(), width, height);
	}

	return Texture(defaultDescHandle, nullptr);
}
