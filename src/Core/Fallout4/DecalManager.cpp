#include "Core/Fallout4/DecalManager.h"

#include "Renderer.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Util.h"
#include "Types/InstanceMask.h"

DecalManager::DecalManager(nvrhi::IDevice* a_device)
{
	m_DecalBuffer = Util::CreateStructuredRingBuffer<DecalData>(a_device, Constants::NUM_DECALS_MAX, "Decal Buffer");
}

namespace
{
	enum Slot : size_t
	{
		Diffuse = 0,
		Normal = 1,
		SmoothnessSpecMask = 7
	};

	// Decals on moving objects are relative to them, multiplicative ones blend differently: neither is supported yet
	bool IsSupported(const RE::BSDeferredDecal::BSDFDecal* a_decal)
	{
		return a_decal && !a_decal->dynamicObject && !a_decal->multiplicative;
	}

	bool AreTexturesLoaded(const RE::BSDeferredDecal::BSDFDecal& a_decal)
	{
		for (const auto slot : { Slot::Diffuse, Slot::Normal, Slot::SmoothnessSpecMask }) {
			const auto* entry = a_decal.textureHandles[slot].entry;
			if (!entry)
				continue;

			const auto* texture = entry->data.get();
			if (!texture || !texture->rendererTexture || !texture->rendererTexture->texture)
				return false;
		}

		return true;
	}
}

DecalManager::CachedDecal::CachedDecal(const BSDFDecal& a_decal, bool a_loading) :
	decal(&a_decal),
	diffuse(a_decal.textureHandles[Slot::Diffuse].entry),
	origin(a_decal.origin.x, a_decal.origin.y, a_decal.origin.z),
	width(a_decal.decalWidth),
	height(a_decal.decalHeight),
	alpha(a_decal.alpha),
	subTex(a_decal.subTex),
	loading(a_loading)
{
}

bool DecalManager::CachedDecal::IsCurrent(const BSDFDecal& a_decal) const
{
	return decal == &a_decal &&
	       diffuse == a_decal.textureHandles[Slot::Diffuse].entry &&
	       origin.x == a_decal.origin.x && origin.y == a_decal.origin.y && origin.z == a_decal.origin.z &&
	       width == a_decal.decalWidth && height == a_decal.decalHeight &&
	       alpha == a_decal.alpha &&
	       subTex == a_decal.subTex &&
	       !(loading && AreTexturesLoaded(a_decal));
}

bool DecalManager::IsCacheCurrent(const RE::BSTArray<RE::NiPointer<BSDFDecal>>& a_decals) const
{
	size_t index = 0;
	for (auto& decal : a_decals) {
		if (!IsSupported(decal.get()))
			continue;

		if (index >= m_CachedDecals.size() || !m_CachedDecals[index].IsCurrent(*decal))
			return false;

		index++;
	}

	return index == m_CachedDecals.size();
}

bool DecalManager::GatherChangedDecals()
{
	m_Decals.clear();

	// Read before the textures: a release during the rebuild causes another one next frame
	const uint32_t textureReleases = m_TextureReleases.load(std::memory_order_acquire);

	auto* shadowSceneNode = Util::Adapter::GetShadowSceneNode(0);
	if (!shadowSceneNode) {
		m_CachedTextureReleases = textureReleases;
		return !m_CachedDecals.empty();
	}

	std::atomic_ref lock(shadowSceneNode->decalLock.lock);
	decltype(lock)::value_type expected = 0;
	while (!lock.compare_exchange_weak(expected, 1)) {
		expected = 0;
		std::this_thread::yield();
	}

	const bool changed = textureReleases != m_CachedTextureReleases || !IsCacheCurrent(shadowSceneNode->decals);
	if (changed) {
		// Only hold references, so the texture lookups run without the lock
		m_Decals.reserve(shadowSceneNode->decals.size());
		for (auto& decal : shadowSceneNode->decals) {
			if (IsSupported(decal.get()))
				m_Decals.push_back(decal);
		}
	}

	lock.store(0);

	m_CachedTextureReleases = textureReleases;
	return changed;
}

const DecalManager::ResolvedTexture& DecalManager::ResolveTexture(RE::BSTextureDB::RHandleType& a_handle)
{
	// Most decals share their textures
	auto [it, inserted] = m_ResolvedTextures.try_emplace(a_handle.entry);
	auto& resolved = it->second;
	if (!inserted)
		return resolved;

	RE::NiPointer<RE::NiTexture> texture;
	RE::BSTextureDB::GetTextureFromHandle(texture, a_handle);

	auto* rendererTexture = Util::Adapter::GetRendererTexture(texture.get());
	if (!rendererTexture || !rendererTexture->texture)
		return resolved;

	const auto [width, height] = Util::Adapter::GetTextureDimensions(rendererTexture);

	resolved.loaded = true;
	resolved.lod = 0.5f * std::log2(std::max(1.0f, static_cast<float>(width) * static_cast<float>(height)));
	resolved.descriptor = Scene::GetSingleton()->GetSceneGraph()->GetTextureManager()->GetDescriptor(rendererTexture, TextureType::Standard);

	return resolved;
}

bool DecalManager::AddDecal(BSDFDecal& a_decal)
{
	const float width = a_decal.decalWidth;
	const float height = a_decal.decalHeight;
	const float depth = a_decal.decalDepth;
	if (width <= 0.0f || height <= 0.0f || depth <= 0.0f || a_decal.alpha <= 0.0f)
		return true;

	// Without a diffuse texture there is no opacity
	if (!a_decal.textureHandles[Slot::Diffuse].entry)
		return true;

	// Returns false while loading, the game doesn't draw the decal until then either
	auto getTexture = [&](Slot a_slot, const eastl::shared_ptr<DescriptorHandle>& a_default, uint16_t& a_outIndex, float* a_outLOD = nullptr) {
		a_outIndex = static_cast<uint16_t>(a_default->Get());

		auto& handle = a_decal.textureHandles[a_slot];
		if (!handle.entry)
			return true;

		const auto& texture = ResolveTexture(handle);
		if (!texture.loaded)
			return false;

		if (texture.descriptor) {
			a_outIndex = static_cast<uint16_t>(texture.descriptor->Get());
			if (a_outLOD)
				*a_outLOD = texture.lod;
		}

		return true;
	};

	auto* renderer = Renderer::GetSingleton();

	DecalData data{};
	float textureLOD = 0.0f;
	if (!getTexture(Slot::Diffuse, renderer->GetGrayTextureDescriptor(), data.DiffuseTexture, &textureLOD) ||
		!getTexture(Slot::Normal, renderer->GetNormalTextureDescriptor(), data.NormalTexture) ||
		!getTexture(Slot::SmoothnessSpecMask, renderer->GetBlackTextureDescriptor(), data.SmoothnessSpecMaskTexture))
		return false;

	// Rows of the projection are the axes of the box: U, V and the projection direction
	const auto& projection = a_decal.projection;
	const float3 axisU(projection[0].x, projection[0].y, projection[0].z);
	const float3 axisV(projection[1].x, projection[1].y, projection[1].z);
	const float3 axisDepth(projection[2].x, projection[2].y, projection[2].z);

	data.Normal = Util::Math::Normalize(-axisDepth);
	data.Tangent = Util::Math::Normalize(axisU);
	data.Bitangent = Util::Math::Normalize(axisV);
	data.Opacity = a_decal.alpha;

	// Tiles 0 to 3 are the quarters of a 2x2 atlas
	const bool isTiled = a_decal.subTex < 4;
	data.UVScale = isTiled ? 0.5f : 1.0f;
	data.UVOffset = isTiled ? float2((a_decal.subTex & 1) * 0.5f, (a_decal.subTex >> 1) * 0.5f) : float2(0.0f, 0.0f);

	data.LODConstant = textureLOD + 0.5f * std::log2(data.UVScale * data.UVScale / (width * height));

	// Unit box, centered on the origin of the decal
	const float transform[12] = {
		axisU.x * width, axisV.x * height, axisDepth.x * depth, a_decal.origin.x,
		axisU.y * width, axisV.y * height, axisDepth.y * depth, a_decal.origin.y,
		axisU.z * width, axisV.z * height, axisDepth.z * depth, a_decal.origin.z
	};

	m_InstanceDescs.push_back(nvrhi::rt::InstanceDesc()
		.setInstanceID(static_cast<uint32_t>(m_DecalData.size()))
		.setInstanceMask(InstanceMask::Decal)
		.setTransform(transform));

	m_DecalData.push_back(data);

	return true;
}

void DecalManager::Update(nvrhi::ICommandList* a_commandList)
{
	const auto& settings = Scene::GetSingleton()->m_Settings;
	if (!settings.AdvancedSettings.Decals || settings.GeneralSettings.Mode != Mode::PathTracing) {
		m_CachedDecals.clear();
		m_DecalData.clear();
		m_InstanceDescs.clear();
		return;
	}

	if (GatherChangedDecals()) {
		m_CachedDecals.clear();
		m_DecalData.clear();
		m_InstanceDescs.clear();

		// The newest are last, and drawn on top
		const size_t first = m_Decals.size() - std::min<size_t>(m_Decals.size(), Constants::NUM_DECALS_MAX);
		for (size_t i = 0; i < m_Decals.size(); i++) {
			const bool loading = i >= first && !AddDecal(*m_Decals[i]);
			m_CachedDecals.push_back(CachedDecal(*m_Decals[i], loading));
		}

		m_Decals.clear();
		m_ResolvedTextures.clear();

		m_DecalBufferDirty.fill(true);
	}

	auto& bufferDirty = m_DecalBufferDirty[Renderer::GetSingleton()->GetCurrentSlot()];
	if (bufferDirty && !m_DecalData.empty())
		a_commandList->writeBuffer(m_DecalBuffer.current(), m_DecalData.data(), m_DecalData.size() * sizeof(DecalData));
	bufferDirty = false;
}

void DecalManager::BuildBox(nvrhi::ICommandList* a_commandList)
{
	if (m_BoxBLAS || m_InstanceDescs.empty())
		return;

	auto* device = Renderer::GetSingleton()->GetDevice();

	constexpr nvrhi::rt::GeometryAABB box{ -0.5f, -0.5f, -0.5f, 0.5f, 0.5f, 0.5f };

	m_BoxBuffer = device->createBuffer(nvrhi::BufferDesc()
		.setByteSize(sizeof(box))
		.setIsAccelStructBuildInput(true)
		.setInitialState(nvrhi::ResourceStates::AccelStructBuildInput)
		.setKeepInitialState(true)
		.setDebugName("Decal Box"));

	a_commandList->writeBuffer(m_BoxBuffer, &box, sizeof(box));

	const auto geometryDesc = nvrhi::rt::GeometryDesc()
		.setAABBs(nvrhi::rt::GeometryAABBs()
			.setBuffer(m_BoxBuffer)
			.setCount(1)
			.setStride(sizeof(box)));

	const auto blasDesc = nvrhi::rt::AccelStructDesc()
		.addBottomLevelGeometry(geometryDesc)
		.setBuildFlags(nvrhi::rt::AccelStructBuildFlags::PreferFastTrace)
		.setDebugName("Decal Box BLAS");

	m_BoxBLAS = device->createAccelStruct(blasDesc);
	nvrhi::utils::BuildBottomLevelAccelStruct(a_commandList, m_BoxBLAS, blasDesc);
}

void DecalManager::WriteInstanceDescs(nvrhi::rt::InstanceDesc* a_outDescs, nvrhi::rt::AccelStructHandle* a_outBLAS) const
{
	const uint64_t blasAddress = m_BoxBLAS ? m_BoxBLAS->getDeviceAddress() : 0;

	for (size_t i = 0; i < m_InstanceDescs.size(); i++) {
		a_outDescs[i] = m_InstanceDescs[i];
		a_outDescs[i].blasDeviceAddress = blasAddress;
		a_outBLAS[i] = m_BoxBLAS;
	}
}
