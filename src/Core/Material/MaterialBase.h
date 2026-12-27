#pragma once

#include "Interop/Material/MaterialBaseData.hlsli"
#include "Constants.h"

#include <atomic>

class MaterialManager;

struct MaterialBase
{
	using Data = MaterialBaseData;

	enum Type : uint16_t
	{
		Lighting = 0,
		Effect = 1,
		Grass = 2,
		Water = 3,
		BloodSplatter = 4,
		DistantTree = 5,
		Particle = 6,
		TruePBR = 7
	};

	MaterialBase() = default;

	MaterialBase(RE::BSShaderMaterial* shaderMaterial, uint64_t offset);

	~MaterialBase();

	void SetManager(const eastl::shared_ptr<MaterialManager>& managerPtr);

	virtual void UpdateData(RE::BSShaderMaterial* shaderMaterial);

	virtual void UpdateTextures(RE::BSShaderMaterial* shaderMaterial);

	virtual Data* GetData() { return m_Data.get(); }

	virtual size_t GetDataSize() { return sizeof(Data); }

	uint64_t GetOffset() const { return m_Offset; }

	size_t GetAllocatedSize() const { return m_AllocatedSize; }

	void SetAllocation(uint64_t offset, size_t size)
	{
		m_Offset = offset;
		m_AllocatedSize = size;
	}

	// Material has to be aligned to 4 bytes by design, so we compress the offset to send as a uint32_t
	uint32_t GetOffsetComp() const { return static_cast<uint32_t>(m_Offset / 4); }

	uint32_t GetHashKey() const { return m_HashKey; }

	// Water re-reads data and textures every frame; others re-read UVs when they change and textures when marked dirty
	void Update(RE::BSShaderMaterial* shaderMaterial);

	// New textures loaded, a texture resource released, or one still loading
	void MarkTexturesDirty() { m_TexturesDirty.store(true, std::memory_order_relaxed); }

	// Type and feature pick the class UpdateData/UpdateTextures cast to
	void SetSourceClass(RE::BSShaderMaterial* shaderMaterial)
	{
		m_SourceType = shaderMaterial->GetType();
		m_SourceFeature = shaderMaterial->GetFeature();
#if defined(FALLOUT4)
		m_SourceUniqueCode = shaderMaterial->uniqueCode;
#endif
	}

	// Replaces the game material's feature, kept across updates
	void OverrideFeature(uint16_t feature)
	{
		m_FeatureOverride = feature;
		GetData()->Feature = feature;
	}

	// False for another material at a reused address
	bool IsSource(RE::BSShaderMaterial* shaderMaterial) const
	{
#if defined(FALLOUT4)
		// Unique materials all share hash key -1
		if (shaderMaterial && shaderMaterial->uniqueCode != m_SourceUniqueCode)
			return false;
#endif
		return shaderMaterial && shaderMaterial->hashKey == m_HashKey &&
		       shaderMaterial->GetType() == m_SourceType && shaderMaterial->GetFeature() == m_SourceFeature;
	}

	protected:
	void Initialize(RE::BSShaderMaterial* shaderMaterial, uint64_t offset)
	{
		m_Offset = offset;
		m_HashKey = shaderMaterial->hashKey;
	}

	eastl::weak_ptr<MaterialManager> m_Manager;

	// SceneGraph owns the manager and outlives every per-frame Update; avoids a contended weak_ptr lock per material per frame
	MaterialManager* m_ManagerRaw = nullptr;

	// Material buffer offset
	uint64_t m_Offset = 0;

	// Size of the block allocated in the material buffer, 0 if there is none
	size_t m_AllocatedSize = 0;

	// Material data sent to the GPU
	eastl::unique_ptr<Data> m_Data;

	uint32_t m_HashKey = std::numeric_limits<uint32_t>::max();

	// Frame of the last Update; the first mesh to claim a frame does the work
	std::atomic<uint64_t> m_LastUpdate = Constants::INVALID_FRAME_INDEX;

	// Set from any thread, cleared by Update
	std::atomic<bool> m_TexturesDirty = false;

	// Game UV offset and scale last read by Update; the initial NaN never matches, so the first Update reads them
	static constexpr float UNREAD_UV = std::numeric_limits<float>::quiet_NaN();
	std::atomic<RE::NiPoint2> m_TexCoordOffset{ RE::NiPoint2(UNREAD_UV, UNREAD_UV) };
	std::atomic<RE::NiPoint2> m_TexCoordScale{ RE::NiPoint2(UNREAD_UV, UNREAD_UV) };
	static_assert(std::atomic<RE::NiPoint2>::is_always_lock_free);

	// Unaffected by OverrideFeature
	RE::BSShaderMaterial::Type m_SourceType{};
	RE::BSShaderMaterial::Feature m_SourceFeature{};
#if defined(FALLOUT4)
	uint32_t m_SourceUniqueCode = 0;
#endif

	static constexpr uint16_t NO_FEATURE_OVERRIDE = std::numeric_limits<uint16_t>::max();
	uint16_t m_FeatureOverride = NO_FEATURE_OVERRIDE;
};
