#include "Core/Mesh/BaseMesh.h"
#include "Core/Mesh/Mesh.h"
#include "Core/Mesh/LandLODMesh.h"
#include "Core/Mesh/TreeAnimMesh.h"
#include "Core/Mesh/SkinnedMesh.h"
#include "Core/Mesh/DynamicMesh.h"
#include "Core/Mesh/SubIndexMesh.h"
#include "Core/Mesh/InstancedMesh.h"
#include "Core/Mesh/MultiStreamInstanceMesh.h"
#include "Renderer.h"
#include "Utils/DXVKInterop.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Core/OmmManager.h"
#include "Types/RE/RE.h"
#include "interop/Triangle.hlsli"

BaseMesh::~BaseMesh()
{
	auto& meshManager = Scene::GetSingleton()->GetSceneGraph()->GetMeshManager();

	for (const auto& entry : m_GeometryEntries)
		if (entry.geometryIndex != UINT16_MAX)
			meshManager->ReleaseGeometryIndex(entry.geometryIndex);

	if (m_MeshIndex != UINT16_MAX)
		meshManager->ReleaseMeshIndex(m_MeshIndex);
}

BaseMesh::SourceBuffers BaseMesh::ReadSourceBuffers([[maybe_unused]] RE::BSTriShape* bsTriShape)
{
	SourceBuffers buffers;

#if defined(FALLOUT4)
	auto* rendererData = Util::Adapter::GetGeometryRuntimeData(bsTriShape).rendererData;
	if (!rendererData)
		return buffers;

	buffers.rendererData = rendererData;
	buffers.vertexBuffer = rendererData->vertexBuffer;
	buffers.indexBuffer = rendererData->indexBuffer;
	buffers.vertexOffset = rendererData->vertexBuffer ? rendererData->vertexBuffer->dataOffset : 0;
	buffers.indexOffset = rendererData->indexBuffer ? rendererData->indexBuffer->dataOffset : 0;
#endif

	return buffers;
}

eastl::unique_ptr<BaseMesh> BaseMesh::Create(RE::BSTriShape* bsTriShape, nvrhi::ICommandList* commandList)
{
	auto validate = [bsTriShape](eastl::unique_ptr<BaseMesh> mesh) -> eastl::unique_ptr<BaseMesh> {
		if (!mesh->IsReady())
			return nullptr;
		mesh->m_SourceBuffers = ReadSourceBuffers(bsTriShape);
		return mesh;
	};

	const auto& geometryData = Util::Adapter::GetGeometryRuntimeData(bsTriShape);

#if defined(FALLOUT4)
	// Fallout 4 skinned shapes keep their renderer data (no skin partitions), so route them by skin instance
	// before the renderer data branch below treats them as static meshes.
	if (geometryData.skinInstance) {
		// Facegen heads keep their morphed positions in the dynamic data; sub-index bodies and armor go through
		// SkinnedMesh's segmented path.
		if (auto* dynamicTriShape = Util::Adapter::AsDynamicTriShape(bsTriShape))
			return validate(eastl::make_unique<DynamicMesh>(dynamicTriShape, commandList));

		return validate(eastl::make_unique<SkinnedMesh>(bsTriShape, commandList));
	}
#endif

	if (geometryData.rendererData) {
		if (auto* extra = Util::Adapter::GetIntegersExtraData(bsTriShape, Constants::ExtraData::LandLOD)) {
			if (extra->size > 0 && extra->value[0] == 4)
				return validate(eastl::make_unique<LandLODMesh>(bsTriShape, commandList));
		}

		if (auto* subIndexTriShape = Util::Adapter::AsSubIndexTriShape(bsTriShape))
			return validate(eastl::make_unique<SubIndexMesh>(subIndexTriShape));

		if (Util::Adapter::AsMultiStreamInstanceTriShape(bsTriShape))
		{
#if defined(SKYRIM)
			// Grass is a multi-stream shape like tree LOD; it carries an owned parent so its
			// per-group merged meshes follow the normal mesh lifecycle.
			auto* shaderProperty = geometryData.shaderProperty;
			if (shaderProperty && shaderProperty->GetRTTI() == Constants::rtti::BSGrassShaderProperty.get())
				return validate(eastl::make_unique<MultiStreamInstanceMesh>(bsTriShape, commandList));
#endif
			return validate(eastl::make_unique<InstancedMesh>(bsTriShape, commandList));
		}

#if defined(FALLOUT4)
		// Does this mean DynamicMesh has rendererData in Fallout4?
		// It would also apply for SkinnedMesh
		if (!geometryData.rendererData->vertexDesc.HasFlag(RE::BSGraphics::Vertex::Flags::VF_VERTEX)) {
			logger::warn("BaseMesh::Create - Mesh {} has no vertex position.", MakeDebugName(bsTriShape).c_str());
			return nullptr;
		}
#endif

#if defined(SKYRIM)
		if (Util::Adapter::IsTreeAnim(geometryData.shaderProperty, geometryData.rendererData->vertexDesc))
			return validate(eastl::make_unique<TreeAnimMesh>(bsTriShape, commandList));
#endif

		return validate(eastl::make_unique<Mesh>(bsTriShape, commandList));
	}

#if !defined(FALLOUT4)
	if (auto bsDynamicTriShape = Util::Adapter::AsDynamicTriShape(bsTriShape))
		return validate(eastl::make_unique<DynamicMesh>(bsDynamicTriShape, commandList));
#endif

	if (geometryData.skinInstance)
		return validate(eastl::make_unique<SkinnedMesh>(bsTriShape, commandList));

	logger::warn("BaseMesh::Create - No renderer data or skin instance for {}", MakeDebugName(bsTriShape));
	return nullptr;
}

eastl::string BaseMesh::MakeDebugName(RE::BSTriShape* bsTriShape)
{
	if (bsTriShape->name.empty())
		return { std::format("{}", fmt::ptr(bsTriShape)).c_str() };

	return { bsTriShape->name.c_str() };
}

void BaseMesh::MarkDirty(DirtyFlags flag) {
	if (flag == DirtyFlags::None)
		return;

	// Mesh-local flags reach the cluster via CommitDirtyFlags(), which BuildClusters scans.
	m_DirtyFlags.set(flag);
}

bool BaseMesh::ValidateCounts(uint32_t numTriangles, uint32_t numVertices)
{
	if (numTriangles == 0) {
		logger::warn("BaseMesh::ValidateCounts - Num triangles equals 0, skipping.");
		return false;
	}

	if (numVertices == 0) {
		logger::warn("BaseMesh::ValidateCounts - Num vertices equals 0, skipping.");
		return false;
	}

	return true;
}

BaseMesh::BufferDescriptor BaseMesh::CreateVulkanBuffer(
	ID3D11Buffer* buffer11,
	const char* debugName,
	const char* logContext,
	const char* resourceKind,
	DescriptorTableManager* descriptorTable)
{
	BufferDescriptor buffer{};

	if (!buffer11) {
		logger::error("{} - D3D11 {} buffer is null", logContext, resourceKind);
		return buffer;
	}

	winrt::com_ptr<IDXGIVkInteropBuffer> interopBuffer;
	auto hr = buffer11->QueryInterface(IID_PPV_ARGS(interopBuffer.put()));
	if (FAILED(hr)) {
		logger::error("{} - Failed to query IDXGIVkInteropBuffer: 0x{:08X}", logContext, static_cast<uint32_t>(hr));
		return buffer;
	}

	VkBuffer vkBuffer = VK_NULL_HANDLE;
	VkDeviceSize sliceOffset = 0;
	VkDeviceSize sliceLength = 0;
	VkDeviceAddress gpuAddress = 0;
	hr = interopBuffer->GetVulkanBufferInfo(&vkBuffer, &sliceOffset, &sliceLength, &gpuAddress);
	if (FAILED(hr) || !vkBuffer) {
		logger::error("{} - GetVulkanBufferInfo failed: 0x{:08X}", logContext, static_cast<uint32_t>(hr));
		return buffer;
	}

	auto bufferDesc = nvrhi::BufferDesc()
		.setByteSize(sliceOffset + sliceLength)
		.setCanHaveRawViews(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setIsAccelStructBuildInput(true)
		.setDebugName(debugName);

	auto device = Renderer::GetSingleton()->GetDevice();
	buffer.m_Buffer = device->createHandleForNativeBuffer(
		nvrhi::ObjectTypes::VK_Buffer,
		nvrhi::Object(vkBuffer),
		bufferDesc);

	if (buffer.m_Buffer) {
		buffer.m_SourceBuffer.copy_from(buffer11);

		buffer.m_Descriptor = descriptorTable->CreateDescriptorHandle(nvrhi::BindingSetItem::RawBuffer_SRV(0, buffer.m_Buffer));
		if (!buffer.m_Descriptor.IsValid())
			return {};
	}
	else {
		logger::error("{} - Failed to create handle for native Vulkan buffer", logContext);
	}

	buffer.m_Offset = sliceOffset;
	return buffer;
}

BaseMesh::BufferDescriptor BaseMesh::CreateDX12Buffer(
	ID3D12Resource* resourceDX12,
	ID3D11Buffer* buffer11,
	const char* debugName,
	const char* logContext,
	const char* resourceKind,
	DescriptorTableManager* descriptorTable,
	uint64_t offset)
{
	BufferDescriptor buffer{};

	if (!resourceDX12 || !buffer11) {
		logger::warn("{} - Missing D3D11 or D3D12 {} buffer, skipping.", logContext, resourceKind);
		return buffer;
	}

	auto resourceDesc = resourceDX12->GetDesc();

	D3D11_BUFFER_DESC resourceDesc11;
	buffer11->GetDesc(&resourceDesc11);

	if (resourceDesc.Width != resourceDesc11.ByteWidth) {
		logger::error("D3D11 ({}) and D3D12 ({}) {} buffer size mismatch.", resourceDesc11.ByteWidth, resourceDesc.Width, resourceKind);
		return buffer;
	}

	// Read only: Fallout 4 packs indices and vertices into shared buffers the raster binds as its index buffer while
	// its vertex shaders read them through SRVs, so every handle tracks the combined read state (no barriers between)
	auto bufferDesc = nvrhi::BufferDesc()
		.setByteSize(resourceDesc.Width)
		.setCanHaveRawViews(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource | nvrhi::ResourceStates::IndexBuffer | nvrhi::ResourceStates::AccelStructBuildInput)
		.setIsAccelStructBuildInput(true)
		.setDebugName(debugName);

	auto device = Renderer::GetSingleton()->GetDevice();
	buffer.m_Buffer = device->createHandleForNativeBuffer(
		nvrhi::ObjectTypes::D3D12_Resource,
		nvrhi::Object(resourceDX12),
		bufferDesc);

	if (buffer.m_Buffer) {
		buffer.m_Descriptor = descriptorTable->CreateDescriptorHandle(nvrhi::BindingSetItem::RawBuffer_SRV(0, buffer.m_Buffer));
		if (!buffer.m_Descriptor.IsValid())
			return {};
	}
	else {
		logger::error("{} - Failed to create handle for native buffer;", logContext);
	}

	buffer.m_Offset = offset;
	return buffer;
}

BaseMesh::BufferDescriptor BaseMesh::CreateIndexBuffer(RE::BSGraphics::TriShape* triShape)
{
#if defined(FALLOUT4)
	return CreateIndexBuffer(triShape->indexBuffer);
#else
	auto* descriptorTable = Scene::GetSingleton()->GetSceneGraph()->GetTriangleDescriptors()->m_DescriptorTable.get();

	if (Renderer::GetSingleton()->IsVulkan()) {
		return CreateVulkanBuffer(
			Util::Adapter::GetD3D11IndexBuffer(triShape),
			"Index Buffer (VK)",
			"BaseMesh::CreateIndexBuffer",
			"index",
			descriptorTable);
	}

	auto* resource = Util::Adapter::GetIndexBufferDX12(triShape);
	auto buffer = CreateDX12Buffer(
		resource,
		Util::Adapter::GetD3D11IndexBuffer(triShape),
		"Index Buffer",
		"BaseMesh::CreateIndexBuffer",
		"index",
		descriptorTable,
		0);
	RegisterIndexPool(buffer, resource);
	return buffer;
#endif
}

#if defined(FALLOUT4)
BaseMesh::BufferDescriptor BaseMesh::CreateIndexBuffer(RE::BSGraphics::IndexBuffer* indexBuffer)
{
	auto* descriptorTable = Scene::GetSingleton()->GetSceneGraph()->GetTriangleDescriptors()->m_DescriptorTable.get();
	auto* buffer11 = indexBuffer ? reinterpret_cast<ID3D11Buffer*>(indexBuffer->buffer) : nullptr;

	if (Renderer::GetSingleton()->IsVulkan()) {
		return CreateVulkanBuffer(
			buffer11,
			"Index Buffer (VK)",
			"BaseMesh::CreateIndexBuffer",
			"index",
			descriptorTable);
	}

	auto* resource = buffer11 ? Scene::GetSingleton()->GetSharedBuffer(indexBuffer->buffer) : nullptr;
	auto buffer = CreateDX12Buffer(
		resource,
		buffer11,
		"Index Buffer",
		"BaseMesh::CreateIndexBuffer",
		"index",
		descriptorTable,
		indexBuffer ? indexBuffer->dataOffset : 0);
	RegisterIndexPool(buffer, resource);
	return buffer;
}
#endif

void BaseMesh::RegisterIndexPool(const BufferDescriptor& buffer, ID3D12Resource* resource)
{
	if (!buffer.m_Descriptor.IsValid())
		return;

	if (auto* pools = Scene::GetSingleton()->GetSceneGraph()->GetIndexPools())
		pools->Register(static_cast<uint32_t>(buffer.m_Descriptor.Get()), resource, buffer.m_Buffer);
}

BaseMesh::BufferDescriptor BaseMesh::CreateVertexBuffer(RE::BSGraphics::TriShape* triShape)
{
	auto* descriptorTable = Scene::GetSingleton()->GetSceneGraph()->GetVertexDescriptors()->m_DescriptorTable.get();

	if (Renderer::GetSingleton()->IsVulkan()) {
		return CreateVulkanBuffer(
			Util::Adapter::GetD3D11VertexBuffer(triShape),
			"Vertex Buffer (VK)",
			"BaseMesh::CreateVertexBuffer",
			"vertex",
			descriptorTable);
	}

#if defined(FALLOUT4)
	const uint64_t offset = triShape->vertexBuffer->dataOffset;
#else
	const uint64_t offset = 0;
#endif

	return CreateDX12Buffer(
		Util::Adapter::GetVertexBufferDX12(triShape),
		Util::Adapter::GetD3D11VertexBuffer(triShape),
		"Vertex Buffer",
		"BaseMesh::CreateVertexBuffer",
		"vertex",
		descriptorTable,
		offset);
}

void BaseMesh::Update([[ maybe_unused ]] nvrhi::ICommandList* commandList)
{ 
	m_Properties.Update(m_BSTriShape, m_Flags.all(Flags::Eyes));
	WriteProperties();

	m_WorldBound = m_BSTriShape->worldBound;

	// Update Transform
	{
		m_World = m_BSTriShape->world;

		const bool isPlayer = m_Cluster ? m_Cluster->IsPlayer() : false;
		const auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();
		const bool drawFirstPerson = isPlayer && sceneGraph->GetDrawFirstPerson();

		m_Flags.set(drawFirstPerson, Flags::FirstPerson);

		float3x4 transform;
		if (drawFirstPerson)
			transform = sceneGraph->GetFirstPersonTransform(m_World);
		else
			XMStoreFloat3x4(&transform, Util::Math::GetXMFromNiTransform(m_World));

		if (m_NeedsPrevInit)
			MarkDirty(DirtyFlags::Transform);
		else if (!Util::Math::MatrixNearEqual(transform, m_Transform))
			MarkDirty(DirtyFlags::Transform);
		else if (!Util::Math::MatrixNearEqual(m_Transform, m_PrevTransform))
			MarkDirty(DirtyFlags::Transform);

		if (m_NeedsPrevInit) {
			m_PrevTransform = transform;
			m_NeedsPrevInit = false;
		}
		else {
			m_PrevTransform = m_Transform;
		}

		m_Transform = transform;

		WriteTransform();
	}

	// Update Geometry Desc opaque flag
	{
		const bool prevAlpha = m_Flags.all(Flags::Alpha);
		const bool alpha = m_Properties.IsAlpha();
		if (prevAlpha != alpha)
		{
			m_Flags.set(alpha, Flags::Alpha);

			for (auto& entry: m_GeometryEntries)
			{
				entry.desc.flags = alpha ? nvrhi::rt::GeometryFlags::None : nvrhi::rt::GeometryFlags::Opaque;
			}

			MarkDirty(DirtyFlags::Alpha);
		}
	}

	SetAlphaHidden(m_Properties.IsFullyTransparent());

	UpdateMaterial();
}

bool BaseMesh::CanStayOffScreen() const
{
	switch (m_Type) {
	case Type::Default:
	case Type::Skinned:
	case Type::Dynamic:
		break;
	case Type::SubIndex:
		// Without an owner the segment clusters are culled by the bound Update gives the segments
		if (!m_Owner)
			return false;
		break;
	default:
		// Tree animation keeps its previous positions on the GPU, instanced meshes update cheaply
		return false;
	}

	// The first person model is placed by Update
	return !(m_Cluster && m_Cluster->IsPlayer());
}

bool BaseMesh::CanSkipUpdate() const
{
	if (!CanStayOffScreen())
		return false;

	// The raster culls whole clusters, so this has to be the bound BLASCluster::UpdateTransform gives them: every
	// mesh that is drawn is also updated.
	return !Scene::GetSingleton()->IsVisibleToRaster(GetLiveClusterBound());
}

const RE::NiBound& BaseMesh::GetLiveClusterBound() const
{
	const auto* object = m_Owner ? m_Owner->Get3D(false) : nullptr;
	return object ? object->worldBound : m_BSTriShape->worldBound;
}

void BaseMesh::SkipUpdate()
{
	// Clusters without an owner are culled by the bound of their mesh
	m_WorldBound = m_BSTriShape->worldBound;
	Suspend();
}

void BaseMesh::Suspend()
{
	m_NeedsPrevInit = true;
}

bool BaseMesh::TouchesLODClipVolume(const Util::Adapter::LODClipVolume& volume) const
{
	if (!volume.active || !m_Properties.IsLOD())
		return false;

	// Conservative sphere vs ellipsoid: in the ellipsoid's unit space the sphere is at most radius / min radius wide
	const auto& center = m_WorldBound.center;
	const float3 delta = {
		(center.x - volume.center.x) / volume.radii.x,
		(center.y - volume.center.y) / volume.radii.y,
		(center.z - volume.center.z) / volume.radii.z
	};

	const float minRadius = std::min({ volume.radii.x, volume.radii.y, volume.radii.z });

	return delta.Length() < 1.0f + Util::Adapter::GetNiBoundRadius(m_WorldBound) / minRadius;
}

void BaseMesh::CommitDirtyFlags()
{
	if (m_DirtyFlags.get() == DirtyFlags::None)
		return;

	// SubIndexMesh has no cluster
	if (m_Cluster)
		m_Cluster->UpdateDirtyFlags(m_DirtyFlags.get());

	// Clear dirty flags after they've been "consumed" by the cluster
	ClearDirtyFlags();
}

nvrhi::rt::GeometryDesc BaseMesh::MakeGeometryDesc(nvrhi::IBuffer* indexBuffer, uint64_t indexOffset, uint32_t indexCount, nvrhi::IBuffer* vertexBuffer, uint64_t vertexOffset, uint16_t vertexStride, uint32_t vertexCount, uint32_t transformIndex, nvrhi::Format vertexFormat)
{
	if (transformIndex == UINT32_MAX)
		logger::critical("Mesh has unitialized transform index");

	return MakeGeometryDesc(
		indexBuffer, indexOffset, indexCount,
		vertexBuffer, vertexOffset, vertexStride, vertexCount,
		Scene::GetSingleton()->GetSceneGraph()->GetTransformBuffer(),
		static_cast<uint64_t>(transformIndex) * sizeof(TransformData),
		vertexFormat);
}

nvrhi::rt::GeometryDesc BaseMesh::MakeGeometryDesc(nvrhi::IBuffer* indexBuffer, uint64_t indexOffset, uint32_t indexCount, nvrhi::IBuffer* vertexBuffer, uint64_t vertexOffset, uint16_t vertexStride, uint32_t vertexCount, nvrhi::IBuffer* transformBuffer, uint64_t transformOffset, nvrhi::Format vertexFormat)
{
	nvrhi::rt::GeometryDesc geometryDesc;

	auto& geometryTriangles = geometryDesc.geometryData.triangles;

	geometryTriangles.indexBuffer = indexBuffer;
	geometryTriangles.indexOffset = indexOffset; // Byte offset into index buffer GPU VA
	geometryTriangles.indexFormat = nvrhi::Format::R16_UINT;
	geometryTriangles.indexCount = indexCount;

	geometryTriangles.vertexBuffer = vertexBuffer;
	geometryTriangles.vertexOffset = vertexOffset; // Byte offset into vertex buffer GPU VA
	geometryTriangles.vertexFormat = vertexFormat;
	geometryTriangles.vertexStride = vertexStride;
	geometryTriangles.vertexCount = vertexCount;

	geometryDesc.setTransformBuffer(transformBuffer, transformOffset);

	geometryDesc.flags = nvrhi::rt::GeometryFlags::Opaque;

	return geometryDesc;
}

void BaseMesh::SetHidden(bool hidden)
{
	const bool wasHidden = m_State.any(State::Hidden);

	m_State.set(hidden, State::Hidden);

	if (wasHidden != hidden)
		MarkDirty(DirtyFlags::Visibility);
}

bool BaseMesh::IsTwoSided()
{
	return m_Properties.GetData().ShaderFlags & Properties::ShaderFlags::kTwoSided;
}

bool BaseMesh::IsHidden() const
{
	return m_State.any(State::Hidden, State::SubIndexHidden, State::AlphaHidden);
}

void BaseMesh::SetAlphaHidden(bool alphaHidden)
{
	const bool wasAlphaHidden = m_State.any(State::AlphaHidden);

	m_State.set(alphaHidden, State::AlphaHidden);

	if (wasAlphaHidden != alphaHidden)
		MarkDirty(DirtyFlags::Visibility);
}

void BaseMesh::OnDestroy() {
	std::scoped_lock lock(m_BSTriShapeMutex);
	m_BSTriShape = nullptr;
}

bool BaseMesh::SetOwner(RE::TESObjectREFR* owner)
{
	if (m_Owner == owner)
		return false;

	m_PrevOwner = m_Owner;
	m_Owner = owner;
	
	// Owner change re-buckets the mesh into another cluster -> both clusters rebuild.
	MarkDirty(DirtyFlags::Visibility);
	
	SetEyeFlag();

	return true;
}

void BaseMesh::SetEyeFlag()
{
	if (!m_Owner)
		return;

	// Once an eye, always an eye.
	if (!m_Flags.none(Flags::Eyes))
		return;

#if defined(SKYRIM)
	auto baseObj = Util::Adapter::GetBaseObject(m_Owner);
	if (!baseObj)
		return;

	auto npc = baseObj->As<RE::TESNPC>();
	if (!npc)
		return;

	auto eyePart = npc->GetCurrentHeadPartByType(RE::BGSHeadPart::HeadPartType::kEyes);
	if (!eyePart)
		return;

	const bool isEye = (strcmp(eyePart->formEditorID.c_str(), m_Name.c_str()) == 0);
	m_Flags.set(isEye, Flags::Eyes);
#endif
}

void BaseMesh::CreateMaterial()
{
	auto shaderProperty = Util::Adapter::GetGeometryRuntimeData(m_BSTriShape).shaderProperty;
	m_Material = Scene::GetSingleton()->GetSceneGraph()->GetMaterial(shaderProperty);
	m_SourceMaterial = m_Material ? shaderProperty->material : nullptr;
}

void BaseMesh::UpdateMaterial()
{
	if (!m_Material)
		return;

	auto* shaderProperty = Util::Adapter::GetGeometryRuntimeData(m_BSTriShape).shaderProperty;
	if (!shaderProperty || !shaderProperty->material)
		return;

	// The property holds its material, so it is alive; a different pointer, or another material at the same
	// address, means the game replaced it and m_Material must follow before reading through its class.
	if (shaderProperty->material != m_SourceMaterial || !m_Material->IsSource(shaderProperty->material)) {
		auto material = Scene::GetSingleton()->GetSceneGraph()->GetMaterial(shaderProperty);
		if (!material)
			return;

		// The material offset and water flag live in the cluster's per-geometry data
		if (material != m_Material)
			MarkDirty(DirtyFlags::Mesh);

		m_Material = eastl::move(material);
		m_SourceMaterial = shaderProperty->material;
	}

	// No-op unless water or marked dirty
	m_Material->Update(m_SourceMaterial);
}

bool BaseMesh::AllocateMeshIndex()
{
	m_MeshIndex = static_cast<uint16_t>(Scene::GetSingleton()->GetSceneGraph()->AllocateMeshIndex());
	return m_MeshIndex != UINT16_MAX;
}

uint16_t BaseMesh::AllocateGeometryIndex()
{
	return static_cast<uint16_t>(Scene::GetSingleton()->GetSceneGraph()->AllocateGeometryIndex());
}


void BaseMesh::WriteProperties() const
{
	const auto& sceneGraph = Scene::GetSingleton()->GetSceneGraph();
	sceneGraph->GetMeshManager()->WritePropertiesData(m_MeshIndex, m_Properties.GetData());
}

void BaseMesh::WriteTransform() const
{
	const auto& sceneGraph = Scene::GetSingleton()->GetSceneGraph();
	sceneGraph->WriteTransformData(m_MeshIndex, m_Transform, m_PrevTransform);
}

void BaseMesh::SetupOpacityMicromap(nvrhi::ICommandList* commandList)
{
	if (!Util::Adapter::GetAlphaProperty(m_BSTriShape))
		return;

	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();
	const auto& ommManager = sceneGraph->GetOmmManager();
	if (!ommManager || !ommManager->IsSupported())
		return;

	m_OmmResource = ommManager->GetOrCreate(m_BSTriShape, commandList);
	if (!m_OmmResource) {
		logger::debug("BaseMesh::SetupOpacityMicromap - OMM Resource not found for {}.", GetName().c_str());
		return;
	}

	m_OmmHash = m_OmmResource->contentHash;

	uint64_t triangleOffset = 0;
	for (auto& entry : m_GeometryEntries) {
		if (entry.desc.geometryType == nvrhi::rt::GeometryType::Triangles) {
			auto& tris = entry.desc.geometryData.triangles;
			tris.opacityMicromap = m_OmmResource->opacityMicromap;
			tris.ommIndexBuffer = m_OmmResource->indexBuffer;
			tris.ommIndexBufferOffset = triangleOffset * sizeof(uint16_t);
			tris.ommIndexFormat = nvrhi::Format::R16_UINT;
			tris.pOmmUsageCounts = m_OmmResource->indexHistogram.data();
			tris.numOmmUsageCounts = static_cast<uint32_t>(m_OmmResource->indexHistogram.size());

			triangleOffset += tris.indexCount / 3;
		}
	}
}