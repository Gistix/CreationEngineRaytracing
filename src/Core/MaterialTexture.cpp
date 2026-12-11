#include "Core/MaterialTexture.h"
#include "Core/MaterialManager.h"
#include "Utils/Adapter.h"

bool MaterialTexture::Update(const RE::NiPointer<RE::NiSourceTexture>& a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type)
{
	auto sourceTexturePtr = reinterpret_cast<RE::NiTexture*>(a_sourceTexture.get());
	if (sourceTexture == sourceTexturePtr)
		return false;

#if defined(SKYRIM)
	texture = MaterialManager::GetTexture(a_sourceTexture, a_defaultDescriptor, a_type);
#elif defined(FALLOUT4)
	texture = MaterialManager::GetTexture(sourceTexturePtr, a_defaultDescriptor, a_type);
#endif
	sourceTexture = sourceTexturePtr;

	return true;
}

bool MaterialTexture::Update(RE::NiTexture* a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type)
{
#if defined(FALLOUT4)
	auto* resource = Util::Adapter::GetTextureResource(a_sourceTexture);
	if (sourceTexture == a_sourceTexture && sourceResource == resource)
		return false;
#else
	if (sourceTexture == a_sourceTexture)
		return false;
#endif

	texture = MaterialManager::GetTexture(a_sourceTexture, a_defaultDescriptor, a_type);
	sourceTexture = a_sourceTexture;
#if defined(FALLOUT4)
	sourceResource = resource;
#endif

	return true;
}
