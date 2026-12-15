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

#if defined(FALLOUT4)
MaterialTexture::~MaterialTexture()
{
	if (!sourceResource)
		return;

	// So a release cannot mark a destroyed material
	std::scoped_lock lock(s_RegistryMutex);
	UnregisterLocked();
}

void MaterialTexture::UnregisterLocked()
{
	// Already removed if the resource was released
	auto it = s_Registry.find(sourceResource);
	if (it == s_Registry.end())
		return;

	auto& textures = it->second;
	textures.erase(eastl::remove(textures.begin(), textures.end(), this), textures.end());
	if (textures.empty())
		s_Registry.erase(it);
}

void MaterialTexture::OnResourceReleased(ID3D11Texture2D* a_resource)
{
	std::scoped_lock lock(s_RegistryMutex);

	auto it = s_Registry.find(a_resource);
	if (it == s_Registry.end())
		return;

	for (auto* texture : it->second)
		texture->owner->MarkTexturesDirty();

	s_Registry.erase(it);
}

bool MaterialTexture::Update(MaterialBase* a_owner, RE::NiTexture* a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type)
{
	owner = a_owner;
	auto* resource = Util::Adapter::GetTextureResource(a_sourceTexture);

	// Still loading: re-read next frame
	if (a_sourceTexture && !resource)
		a_owner->MarkTexturesDirty();

	if (sourceTexture == a_sourceTexture && sourceResource == resource)
		return false;

	if (resource != sourceResource) {
		std::scoped_lock lock(s_RegistryMutex);

		if (sourceResource)
			UnregisterLocked();

		if (resource) {
			s_Registry[resource].push_back(this);

			// Swapped before this entry existed: re-read next frame
			if (Util::Adapter::GetTextureResource(a_sourceTexture) != resource)
				a_owner->MarkTexturesDirty();
		}
	}

	texture = MaterialManager::GetTexture(a_sourceTexture, a_defaultDescriptor, a_type);
	sourceTexture = a_sourceTexture;
	sourceResource = resource;

	return true;
}
#else
bool MaterialTexture::Update(RE::NiTexture* a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type)
{
	if (sourceTexture == a_sourceTexture)
		return false;

	texture = MaterialManager::GetTexture(a_sourceTexture, a_defaultDescriptor, a_type);
	sourceTexture = a_sourceTexture;

	return true;
}
#endif
