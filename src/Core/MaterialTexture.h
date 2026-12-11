#pragma once

#include <PCH.h>

#include "Core/Texture.h"
#include "Core/TextureManager.h"

struct MaterialTexture
{
	Texture texture;
	RE::NiTexture* sourceTexture = nullptr;

#if defined(FALLOUT4)
	// D3D11 texture behind sourceTexture when it was read. Texture streaming swaps it inside the live
	// BSGraphics::Texture (mip upgrade/degrade), and it is null until the first load finishes.
	ID3D11Texture2D* sourceResource = nullptr;
#endif

	bool Update(const RE::NiPointer<RE::NiSourceTexture>& a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type = TextureType::Standard);
	bool Update(RE::NiTexture* a_sourceTexture, const eastl::shared_ptr<DescriptorHandle>& a_defaultDescriptor, TextureType a_type = TextureType::Standard);
};
