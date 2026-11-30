#pragma once

#include "Interop/Material/MaterialBaseData.hlsli"
#include "Constants.h"

#include <atomic>
#include <mutex>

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

	void Update(RE::BSShaderMaterial* shaderMaterial);

#if defined(FALLOUT4)
	// Re-reads only the textures, once per frame. Texture streaming swaps the D3D11 texture behind an
	// unchanged NiTexture; MaterialTexture compares it with the one it captured and re-fetches on change.
	void RefreshTextures(RE::BSShaderMaterial* shaderMaterial);

	// UpdateTextures casts to the class this was built from; a material of another class at a reused
	// address (same hash key) must not be read through it.
	void SetSourceVtable(const RE::BSShaderMaterial* shaderMaterial) { m_SourceVtable = *reinterpret_cast<const void* const*>(shaderMaterial); }
	bool IsSourceClass(const RE::BSShaderMaterial* shaderMaterial) const { return m_SourceVtable && m_SourceVtable == *reinterpret_cast<const void* const*>(shaderMaterial); }
#endif

#if defined(FALLOUT4)
	virtual void UpdatePBR([[maybe_unused]] RE::BSShaderProperty* shaderProperty) {};
#endif

	protected:
	void Initialize(RE::BSShaderMaterial* shaderMaterial, uint64_t offset)
	{
		m_Offset = offset;
		m_HashKey = shaderMaterial->hashKey;
	}
	eastl::weak_ptr<MaterialManager> m_Manager;

	// Material buffer offset
	uint64_t m_Offset = 0;

	// Size of the block allocated in the material buffer, 0 if there is none
	size_t m_AllocatedSize = 0;

	// Material data sent to the GPU
	eastl::unique_ptr<Data> m_Data;

	uint32_t m_HashKey = std::numeric_limits<uint32_t>::max();

	uint64_t m_LastUpdate = Constants::INVALID_FRAME_INDEX;

#if defined(FALLOUT4)
	// Frame of the last RefreshTextures; meshes sharing this material call it from parallel workers.
	std::atomic<uint64_t> m_LastTextureRefresh = Constants::INVALID_FRAME_INDEX;

	const void* m_SourceVtable = nullptr;
#endif

	// Serializes Update() across workers when meshes share this material within a frame.
	std::mutex m_UpdateMutex;
};
