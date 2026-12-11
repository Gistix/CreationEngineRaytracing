#include "Core/Mesh/DynamicMesh.h"
#include "Renderer.h"
#include "Util.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Types/RE/RE.h"

#if defined(FALLOUT4)
#	include <DirectXPackedVector.h>
#endif

DynamicMesh::DynamicMesh(RE::BSDynamicTriShape* bsDynamicTriShape, nvrhi::ICommandList* commandList) :
	SkinnedMesh()
{
	m_Name = MakeDebugName(bsDynamicTriShape);
	m_BSTriShape = bsDynamicTriShape;
	m_Type = Type::Dynamic;

	auto device = Renderer::GetSingleton()->GetDevice();

	const uint32_t dynamicDataSize = Util::Adapter::GetDynamicDataSize(bsDynamicTriShape);

	if (dynamicDataSize == 0) {
		logger::warn("DynamicMesh::DynamicMesh - No dynamic data for {}", m_Name);
		return;
	}

	const auto& geometryData = Util::Adapter::GetGeometryRuntimeData(bsDynamicTriShape);

#if defined(SKYRIM)
	auto* skinInstance = geometryData.skinInstance;
	if (!skinInstance) {
		logger::warn("DynamicMesh::DynamicMesh - No skin instance for {}", m_Name);
		return;
	}

	const auto& skinPartition = skinInstance->skinPartition;
	if (!skinPartition || skinPartition->numPartitions == 0) {
		logger::warn("DynamicMesh::DynamicMesh - No skin partitions for {}", m_Name);
		return;
	}

	auto* basePartitionBuffer = skinPartition->partitions[0].buffData;
	if (!basePartitionBuffer) {
		logger::warn("DynamicMesh::DynamicMesh - No base partition buffer for {}", m_Name);
		return;
	}

	const uint32_t vertexCount = skinPartition->vertexCount;

	if (!ValidateCounts(skinPartition->partitions[0].triangles, vertexCount))
		return;

	m_VertexBuffer = CreateVertexBuffer(basePartitionBuffer);
	if (!m_VertexBuffer.m_Buffer)
		return;

	if (!AllocateMeshIndex())
		return;

	m_VertexCount = vertexCount;

	const uint16_t vertexStride = Util::Geometry::GetStoredVertexSize(basePartitionBuffer->vertexDesc);

	if (!CreateSkinningBuffers(commandList, basePartitionBuffer, vertexCount, vertexStride))
		return;

#elif defined(FALLOUT4)
	auto* rendererData = geometryData.rendererData;
	if (!rendererData) {
		logger::warn("DynamicMesh::DynamicMesh - No renderer data for {}", m_Name);
		return;
	}

	const auto& triShapeData = Util::Adapter::GetTrishapeRuntimeData(bsDynamicTriShape);
	const uint32_t vertexCount = triShapeData.vertexCount;

	if (!ValidateCounts(triShapeData.triangleCount, vertexCount))
		return;

	m_VertexBuffer = CreateVertexBuffer(rendererData);
	if (!m_VertexBuffer.m_Buffer)
		return;

	if (!AllocateMeshIndex())
		return;

	m_VertexCount = vertexCount;

	const uint16_t vertexStride = Util::Geometry::GetStoredVertexSize(rendererData->vertexDesc);

	if (!CreateSkinningBuffers(commandList, rendererData, vertexCount, vertexStride))
		return;

	// The engine keeps half-precision positions (BSDynamicTriShape::UpdateDynamicPositions), at the dynamic
	// vertex size from the vertex desc; they are widened to the float4 layout below.
	m_DynamicStride = (static_cast<uint32_t>(*reinterpret_cast<const uint64_t*>(&geometryData.vertexDesc)) >> 2) & 0x3C;
	if (m_DynamicStride < 6) {
		logger::warn("DynamicMesh::DynamicMesh - Unexpected dynamic vertex size {} for {}", m_DynamicStride, m_Name);
		return;
	}
#endif

#if defined(SKYRIM)
	const uint32_t positionDataSize = dynamicDataSize;
#elif defined(FALLOUT4)
	const uint32_t positionDataSize = m_VertexCount * static_cast<uint32_t>(sizeof(float4));
#endif

	// Dynamic positions are float4 per vertex; the BLAS reads them as RGB32_FLOAT with a float4
	// stride so the trailing w component is skipped.
	m_DynamicData.resize(positionDataSize, 0u);

	Util::Adapter::UpdateDynamicData(this, bsDynamicTriShape);

	// Live (skinning output) positions; BLAS source. Sized for two vertex sets:
	// current positions in [0, vertexCount), previous-frame positions in [vertexCount, 2 * vertexCount).
	auto liveBufferDesc = nvrhi::BufferDesc()
		.setByteSize(2ull * positionDataSize)
		.setStructStride(sizeof(float4))
		.setCanHaveUAVs(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setIsAccelStructBuildInput(true)
		.setDebugName(std::format("{} - Dynamic (Live)", m_Name.c_str()));

	m_DynamicBuffer = device->createBuffer(liveBufferDesc);
	if (!m_DynamicBuffer)
		return;

	// Original (rest/morph) positions copied from the game each frame; skinning input.
	auto originalBufferDesc = nvrhi::BufferDesc()
		.setByteSize(positionDataSize)
		.setStructStride(sizeof(float4))
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setDebugName(std::format("{} - Dynamic (Original)", m_Name.c_str()));

	m_OriginalDynamicBuffer = device->createBuffer(originalBufferDesc);
	if (!m_OriginalDynamicBuffer)
		return;

	// Register at a shared dynamic slot: original -> SRV (input), live -> UAV (output).
	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

	m_DynamicDescriptor = sceneGraph->GetDynamicVertexReadDescriptors()->m_DescriptorTable->CreateDescriptorHandle(
		nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_OriginalDynamicBuffer));
	if (!m_DynamicDescriptor.IsValid())
		return;

	device->writeDescriptorTable(
		sceneGraph->GetDynamicVertexWriteDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_UAV(m_DynamicDescriptor.Get(), m_DynamicBuffer));

	// Live (skinned) dynamic positions exposed as SRV so the RT shading path can reconstruct Vertex::Position.
	device->writeDescriptorTable(
		sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_SRV(m_DynamicDescriptor.Get(), m_DynamicBuffer));

	// The BLAS reads the live dynamic positions (skinning output).
	if (!BuildSkinned(bsDynamicTriShape, m_DynamicBuffer, static_cast<uint16_t>(sizeof(float4)), false, nvrhi::Format::RGB32_FLOAT))
		return;

	// Morphs always go through VertexAnimation, which produces the skinning input.
	m_IsTreeAnim = Util::Adapter::IsTreeAnim(geometryData.shaderProperty, m_VertexDesc);
	if (!CreateAnimatedPositionBuffer())
		return;

	// The animated positions start uninitialized; always run the first evaluation.
	m_NeedsUpload = true;

	CreateMaterial();

	SetupOpacityMicromap(commandList);

	InitSkinToBones(bsDynamicTriShape);

	InitDismemberSkin(Util::Adapter::GetGeometryRuntimeData(bsDynamicTriShape).skinInstance);
	m_IsReady = m_Material != nullptr;
}

void DynamicMesh::UpdateDynamicData(void* dynamicData, uint32_t dataSize)
{
#if defined(SKYRIM)
	if (std::memcmp(m_DynamicData.data(), dynamicData, dataSize) == 0)
		return;

	std::memcpy(m_DynamicData.data(), dynamicData, dataSize);

	m_NeedsUpload = true;
#elif defined(FALLOUT4)
	if (!dynamicData || m_DynamicStride == 0)
		return;

	// Widen half xyz(w) to the float4 layout; w carries tangent.x like the static half4 positions.
	const uint32_t vertexCount = std::min(m_VertexCount, dataSize / m_DynamicStride);
	const auto* source = static_cast<const uint8_t*>(dynamicData);

	const size_t sourceSize = static_cast<size_t>(vertexCount) * m_DynamicStride;
	if (m_SourceData.size() == sourceSize && std::memcmp(m_SourceData.data(), source, sourceSize) == 0)
		return;

	m_SourceData.assign(source, source + sourceSize);

	auto* destination = reinterpret_cast<float4*>(m_DynamicData.data());
	const bool hasW = m_DynamicStride >= 8;

	bool changed = false;
	for (uint32_t i = 0; i < vertexCount; i++) {
		const auto* halves = reinterpret_cast<const DirectX::PackedVector::HALF*>(source + static_cast<size_t>(i) * m_DynamicStride);
		const float4 position(
			DirectX::PackedVector::XMConvertHalfToFloat(halves[0]),
			DirectX::PackedVector::XMConvertHalfToFloat(halves[1]),
			DirectX::PackedVector::XMConvertHalfToFloat(halves[2]),
			hasW ? DirectX::PackedVector::XMConvertHalfToFloat(halves[3]) : 0.0f);

		if (std::memcmp(&destination[i], &position, sizeof(float4)) != 0) {
			destination[i] = position;
			changed = true;
		}
	}

	if (changed)
		m_NeedsUpload = true;
#endif
}

#if defined(FALLOUT4)
void DynamicMesh::Update(nvrhi::ICommandList* commandList)
{
	Util::Adapter::UpdateDynamicData(this, static_cast<RE::BSDynamicTriShape*>(m_BSTriShape));

	SkinnedMesh::Update(commandList);
}
#endif

void DynamicMesh::SetSkinningBufferStates(nvrhi::ICommandList* commandList, bool writing)
{
	SkinnedMesh::SetSkinningBufferStates(commandList, writing);
	if (writing)
		commandList->setBufferState(m_OriginalDynamicBuffer, nvrhi::ResourceStates::ShaderResource);

	commandList->setBufferState(m_DynamicBuffer, writing
		? nvrhi::ResourceStates::UnorderedAccess
		: nvrhi::ResourceStates::ShaderResource | nvrhi::ResourceStates::AccelStructBuildInput);
}

bool DynamicMesh::UpdateAnimationSource(nvrhi::ICommandList* commandList)
{
	if (!m_NeedsUpload)
		return false;

	// Upload the latest morph positions to the VertexAnimation source.
	// Static mutex serializes concurrent uploads from parallel worker threads.
	{
		static std::mutex uploadMutex;
		std::scoped_lock lock(uploadMutex);
		commandList->writeBuffer(m_OriginalDynamicBuffer, m_DynamicData.data(), m_DynamicData.size());
	}

	m_NeedsUpload = false;
	return true;
}

void DynamicMesh::CollectOwnedBuffers(OwnedBufferStats& stats) const
{
	SkinnedMesh::CollectOwnedBuffers(stats);
	stats.dynamicMeshCount++;
	if (m_DynamicBuffer) {
		stats.dynamicLiveBytes += m_DynamicBuffer->getDesc().byteSize;
	}
	if (m_OriginalDynamicBuffer) {
		stats.dynamicOriginalBytes += m_OriginalDynamicBuffer->getDesc().byteSize;
	}
}
