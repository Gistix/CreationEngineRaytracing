#pragma once

#include <PCH.h>

#include "Decal.hlsli"
#include "Types/RE/RE.h"
#include "Framework/DescriptorTableManager.h"
#include "Types/RingBuffer.h"

#include <ankerl/unordered_dense.h>
#include <atomic>

// Deferred decals (puddles, stains, bullet holes...). They have no geometry: the game projects boxes onto its G-buffer.
// Each one is an instance of a shared unit box in the scene TLAS, only visible to rays that use InstanceMask::Decal.
// The decal data is kept between frames, until a decal changes or the game releases a texture.
class DecalManager
{
	using BSDFDecal = RE::BSDeferredDecal::BSDFDecal;

	// What the data of a decal was made from. The decal isn't referenced, so its address alone can't identify it.
	struct CachedDecal
	{
		const BSDFDecal* decal;
		const RE::BSTextureDB::Entry* diffuse;
		float3 origin;
		float width;
		float height;
		float alpha;
		uint8_t subTex;
		bool loading;  // Left out until its textures load

		CachedDecal(const BSDFDecal& a_decal, bool a_loading);
		bool IsCurrent(const BSDFDecal& a_decal) const;
	};
	eastl::vector<CachedDecal> m_CachedDecals;

	struct ResolvedTexture
	{
		eastl::shared_ptr<DescriptorHandle> descriptor;  // Null if it can't be shared
		float lod = 0.0f;
		bool loaded = false;
	};

	// Only filled during a rebuild
	std::vector<RE::NiPointer<BSDFDecal>> m_Decals;
	ankerl::unordered_dense::map<const RE::BSTextureDB::Entry*, ResolvedTexture> m_ResolvedTextures;

	// Texture streaming swaps the D3D11 resources in place, then releases the old ones
	std::atomic<uint32_t> m_TextureReleases = 0;
	uint32_t m_CachedTextureReleases = 0;

	eastl::vector<DecalData> m_DecalData;
	RingBuffer m_DecalBuffer;
	eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_DecalBufferDirty{};

	eastl::vector<nvrhi::rt::InstanceDesc> m_InstanceDescs;

	nvrhi::BufferHandle m_BoxBuffer;
	nvrhi::rt::AccelStructHandle m_BoxBLAS;

	bool IsCacheCurrent(const RE::BSTArray<RE::NiPointer<BSDFDecal>>& a_decals) const;
	// References the decals to rebuild from, false if the cache is still current
	bool GatherChangedDecals();
	const ResolvedTexture& ResolveTexture(RE::BSTextureDB::RHandleType& a_handle);
	// Returns false if its textures are still loading
	bool AddDecal(BSDFDecal& a_decal);

public:
	DecalManager(nvrhi::IDevice* a_device);

	// The game released a texture (any thread)
	void OnTextureReleased() { m_TextureReleases.fetch_add(1, std::memory_order_release); }

	// Updates and uploads the decals that changed
	void Update(nvrhi::ICommandList* a_commandList);

	// Builds the shared box once, before the TLAS that uses it
	void BuildBox(nvrhi::ICommandList* a_commandList);

	uint32_t GetNumInstances() const { return static_cast<uint32_t>(m_InstanceDescs.size()); }
	void WriteInstanceDescs(nvrhi::rt::InstanceDesc* a_outDescs, nvrhi::rt::AccelStructHandle* a_outBLAS) const;

	nvrhi::IBuffer* GetBuffer() const { return m_DecalBuffer.current(); }
};
