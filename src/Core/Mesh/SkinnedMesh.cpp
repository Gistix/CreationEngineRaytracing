#include "Core/Mesh/SkinnedMesh.h"
#include "Renderer.h"
#include "Util.h"
#include "Constants.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Utils/Adapter.h"
#include "Renderer/RenderNode.h"
#include "Pass/Raytracing/Common/Skinning.h"
#include "Pass/Raytracing/Common/VertexAnimation.h"
#include "Types/RE/RE.h"

SkinnedMesh::SkinnedMesh(RE::BSTriShape* bsTriShape, nvrhi::ICommandList* commandList)
{
	m_Name = MakeDebugName(bsTriShape);
	m_BSTriShape = bsTriShape;
	m_Type = Type::Skinned;

	const auto& geometryData = Util::Adapter::GetGeometryRuntimeData(bsTriShape);

#if defined(SKYRIM)
	auto* skinInstance = geometryData.skinInstance;
	if (!skinInstance) {
		logger::warn("SkinnedMesh::SkinnedMesh - No skin instance for {}", m_Name);
		return;
	}

	const auto& skinPartition = skinInstance->skinPartition;
	if (!skinPartition || skinPartition->numPartitions == 0) {
		logger::warn("SkinnedMesh::SkinnedMesh - No skin partitions for {}", m_Name);
		return;
	}

	auto* basePartitionBuffer = skinPartition->partitions[0].buffData;
	if (!basePartitionBuffer) {
		logger::warn("SkinnedMesh::SkinnedMesh - No base partition buffer for {}", m_Name);
		return;
	}

	const uint32_t vertexCount = skinPartition->vertexCount;

	if (!ValidateCounts(skinPartition->partitions[0].triangles, vertexCount))
		return;

	// All partitions share a single vertex buffer; create it once from the first partition.
	// This native buffer is the original (rest-pose) source consumed by the skinning pass.
	m_VertexBuffer = CreateVertexBuffer(basePartitionBuffer);
	if (!m_VertexBuffer.m_Buffer)
		return;

	if (!AllocateMeshIndex())
		return;

	m_VertexCount = vertexCount;

	const uint16_t vertexStride = Util::Geometry::GetStoredVertexSize(basePartitionBuffer->vertexDesc);

	// Create the live (output) buffer + prev positions and register everything at the shared slot.
	// The BLAS reads the live buffer (skinning output), not the native original.
	if (!CreateSkinningBuffers(commandList, basePartitionBuffer, vertexCount, vertexStride))
		return;

	if (!BuildSkinned(bsTriShape, m_LiveVertexBuffer, vertexStride, true))
		return;
#elif defined(FALLOUT4)
	auto* rendererData = geometryData.rendererData;
	if (!rendererData) {
		logger::warn("SkinnedMesh::SkinnedMesh - No renderer data for {}", m_Name);
		return;
	}

	const auto& triShapeData = Util::Adapter::GetTrishapeRuntimeData(bsTriShape);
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

	// Half-precision skins: writing skinned positions back into the half layout quantizes every animated
	// vertex, so the BLAS and shading read a full-precision float4 copy instead.
	if (Util::Geometry::GetVertexPositionFormat(rendererData->vertexDesc) != nvrhi::Format::RGB32_FLOAT) {
		if (!CreateFloatPositionBuffer(vertexCount))
			return;

		if (!BuildSkinned(bsTriShape, m_FloatPositionBuffer, static_cast<uint16_t>(sizeof(float4)), true, nvrhi::Format::RGB32_FLOAT))
			return;
	}
	else if (!BuildSkinned(bsTriShape, m_LiveVertexBuffer, vertexStride, true))
		return;
#endif

	// Skinned tree leaves sway in model space before skinning (vanilla TREE_ANIM).
	m_IsTreeAnim = Util::Adapter::IsTreeAnim(geometryData.shaderProperty, m_VertexDesc);
	if (m_IsTreeAnim && !CreateAnimatedPositionBuffer())
		return;

	CreateMaterial();

	SetupOpacityMicromap(commandList);

	InitSkinToBones(bsTriShape);

	InitDismemberSkin(geometryData.skinInstance);
	m_IsReady = m_Material != nullptr;
}

void SkinnedMesh::InitSkinToBones(RE::BSGeometry* geometry)
{
	auto skinData = Util::Adapter::GetSkinData(geometry);
	if (!skinData.hasSkin || skinData.numBones == 0)
		return;

	m_SkinToBones.resize(skinData.numBones);
#if defined(SKYRIM)
	auto skinInstance = Util::Adapter::GetGeometryRuntimeData(geometry).skinInstance;
	auto* niSkinData = skinInstance->skinData.get();
	for (uint32_t i = 0; i < skinData.numBones; i++)
		Util::Math::PackNiTransform(niSkinData->boneData[i].skinToBone, m_SkinToBones[i]);
#elif defined(FALLOUT4)
	RE::NiTransform identity;
	identity.rotate.MakeIdentity();
	identity.translate = RE::NiPoint3(0.0f, 0.0f, 0.0f);
	identity.scale = 1.0f;
	for (uint32_t i = 0; i < skinData.numBones; i++) {
		if (auto* transform = Util::Adapter::GetSkinToBoneTransform(geometry, i))
			Util::Math::PackNiTransform(*transform, m_SkinToBones[i]);
		else
			Util::Math::PackNiTransform(identity, m_SkinToBones[i]);
	}
#endif
}

void SkinnedMesh::InitDismemberSkin(RE::NiObject* skinInstance)
{
#if defined(SKYRIM)
	const bool isDismemberSkinInstance = netimmerse_cast<RE::BSDismemberSkinInstance*>(skinInstance) != nullptr;
#elif defined(FALLOUT4)
	const bool isDismemberSkinInstance = false;
#endif
	if (!isDismemberSkinInstance)
		return;

	m_Flags.set(Flags::DismemberSkinInstance);
	Util::Geometry::GetDismemberPartitionVisibility(skinInstance, m_PartitionVisibility);
	RefreshVisibleGeometryCache();
}

bool SkinnedMesh::CreateSkinningBuffers(nvrhi::ICommandList* commandList, RE::BSGraphics::TriShape* sourceTriShape, uint32_t vertexCount, uint16_t vertexStride)
{
	auto device = Renderer::GetSingleton()->GetDevice();
	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

	const uint32_t slot = m_VertexBuffer.m_Descriptor.Get();
	const size_t meshVertexSize = static_cast<size_t>(vertexCount) * vertexStride;
	size_t vertexBufferSize = meshVertexSize;

	// Model space normal maps require that we store the skinning TBN so they are transformed properly into world space
	if (Util::Adapter::GetGeometryRuntimeData(m_BSTriShape).shaderProperty->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kModelSpaceNormals)) {
		m_ModelSpaceNormal = true;

		// Rotation stored as a quaternion
		vertexBufferSize += 8ull * vertexCount;	
	}

	// Live (output) buffer: device-owned, raw-viewable + UAV + BLAS input.
	auto liveBufferDesc = nvrhi::BufferDesc()
		.setByteSize(vertexBufferSize)
		.setCanHaveRawViews(true)
		.setCanHaveUAVs(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setIsAccelStructBuildInput(true)
		.setDebugName(std::format("{} (Live Vertex Buffer)", m_Name.c_str()).c_str());

	m_LiveVertexBuffer = device->createBuffer(liveBufferDesc);
	if (!m_LiveVertexBuffer)
		return false;

	// Seed the live buffer from the CPU rest-pose data (carries UV/color/etc. that skinning never writes).
	// Avoids barriering the shared native source buffer, which several meshes wrap independently.
	const size_t seedSize = static_cast<size_t>(vertexCount) * vertexStride;
	if (const auto* vertexData = Util::Adapter::GetVertexData(sourceTriShape)) {
		commandList->writeBuffer(m_LiveVertexBuffer, vertexData, seedSize);
	}
	else {
		// No CPU copy: Fallout 4 dismemberment caps are built on the vertex buffer the cut compute shader writes on the GPU
		// (BSDismember::DismemberCSData), created without initial data. The shader has already run by the time the cap shape
		// exists, and the buffer is a bypass-heap one owned by this shape alone, so copying from it is safe.
		commandList->copyBuffer(m_LiveVertexBuffer, 0, m_VertexBuffer.m_Buffer, m_VertexBuffer.m_Offset, seedSize);
	}

	// Skinning may not run before the first read (off-screen meshes), and a zero quaternion normalizes to NaN.
	if (m_ModelSpaceNormal) {
		// Identity (0, 0, 0, 1) as four halves
		const eastl::vector<uint64_t> identityRotations(vertexCount, 0x3C00000000000000ull);
		commandList->writeBuffer(m_LiveVertexBuffer, identityRotations.data(), identityRotations.size() * sizeof(uint64_t), meshVertexSize);
	}

	commandList->setBufferState(m_LiveVertexBuffer,
		nvrhi::ResourceStates::ShaderResource | nvrhi::ResourceStates::AccelStructBuildInput);
	commandList->commitBarriers();

	// Prev-position buffer (float3 per vertex) for per-vertex motion vectors.
	auto prevPositionBufferDesc = nvrhi::BufferDesc()
		.setByteSize(sizeof(float3) * vertexCount)
		.setStructStride(sizeof(float3))
		.setCanHaveUAVs(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setDebugName(std::format("{} (Prev Position Buffer)", m_Name.c_str()).c_str());

	m_PrevPositionBuffer = device->createBuffer(prevPositionBufferDesc);
	if (!m_PrevPositionBuffer)
		return false;

	// RT reads the live buffer (repoint the slot previously set to the native buffer).
	device->writeDescriptorTable(sceneGraph->GetVertexDescriptors()->m_DescriptorTable->GetDescriptorTable(),
		nvrhi::BindingSetItem::RawBuffer_SRV(slot, m_LiveVertexBuffer));

	// Skinning reads the original (native) buffer.
	device->writeDescriptorTable(sceneGraph->GetVertexCopyDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::RawBuffer_SRV(slot, m_VertexBuffer.m_Buffer, nvrhi::BufferRange(m_VertexBuffer.m_Offset, meshVertexSize)));

	// Skinning writes the live buffer.
	device->writeDescriptorTable(sceneGraph->GetVertexWriteDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::RawBuffer_UAV(slot, m_LiveVertexBuffer));

	// Prev positions: SRV (RT read) + UAV (skinning write).
	device->writeDescriptorTable(sceneGraph->GetPrevPositionDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_SRV(slot, m_PrevPositionBuffer));
	device->writeDescriptorTable(sceneGraph->GetPrevPositionWriteDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_UAV(slot, m_PrevPositionBuffer));
	return true;
}

bool SkinnedMesh::BuildSkinned(RE::BSTriShape* bsTriShape, nvrhi::IBuffer* vertexBuffer, uint16_t vertexStride, bool requireSharedNativeVertexBuffer,
	nvrhi::Format positionFormat)
{
	(void)requireSharedNativeVertexBuffer;
#if defined(SKYRIM)
	const auto& geometryData = bsTriShape->GetGeometryRuntimeData();
	auto* skinInstance = geometryData.skinInstance.get();
	if (!skinInstance)
		return false;

	const auto& skinPartition = skinInstance->skinPartition;
	if (!skinPartition || skinPartition->numPartitions == 0)
		return false;

	auto* basePartitionBuffer = skinPartition->partitions[0].buffData;

	const uint32_t vertexCount = skinPartition->vertexCount;

	std::memcpy(&m_VertexDesc, &basePartitionBuffer->vertexDesc, sizeof(m_VertexDesc));

	m_IndexBuffers.reserve(skinPartition->numPartitions);
	m_GeometryEntries.reserve(skinPartition->numPartitions);
	m_GeometryPartitionIndices.reserve(skinPartition->numPartitions);

	for (size_t i = 0; i < skinPartition->numPartitions; i++)
	{
		const auto& partition = skinPartition->partitions[i];

		auto* partitionBuffer = partition.buffData;
		if (!partitionBuffer) {
			logger::warn("SkinnedMesh::BuildSkinned - Partition {} has no buffer for {}, skipping partition.", i, m_Name);
			continue;
		}

		if (partition.triangles == 0) {
			logger::warn("SkinnedMesh::BuildSkinned - Partition {} has no triangles for {}, skipping partition.", i, m_Name);
			continue;
		}

		// Enforce the single-vertex-buffer invariant: every partition must reference the same vertex buffer.
		if (requireSharedNativeVertexBuffer && partitionBuffer->vertexBuffer != basePartitionBuffer->vertexBuffer) {
			logger::warn("SkinnedMesh::BuildSkinned - Partition {} vertex buffer differs from partition 0 for {}, skipping mesh.", i, m_Name);
			return false;
		}

		auto indexBuffer = CreateIndexBuffer(partitionBuffer);
		if (!indexBuffer.m_Buffer) {
			logger::warn("SkinnedMesh::BuildSkinned - Failed to create partition {} index buffer for {}, skipping mesh.", i, m_Name);
			return false;
		}

		const uint32_t indexCount = static_cast<uint32_t>(partition.triangles) * 3;

		const nvrhi::Format vertexFormat = positionFormat != nvrhi::Format::UNKNOWN ? positionFormat : Util::Geometry::GetVertexPositionFormat(partitionBuffer->vertexDesc);
		const auto geometryIndex = AllocateGeometryIndex();
		if (geometryIndex == UINT16_MAX)
			return false;

		auto& emplacedIndexBuffer = m_IndexBuffers.emplace_back(std::move(indexBuffer));
		m_GeometryEntries.push_back({ MakeGeometryDesc(emplacedIndexBuffer.m_Buffer, emplacedIndexBuffer.m_Offset, indexCount, vertexBuffer, 0, vertexStride, vertexCount, GetMeshIndex(), vertexFormat), geometryIndex });
		m_GeometryPartitionIndices.push_back(i);
	}
#elif defined(FALLOUT4)
	// FO4 doesn't use NiSkinPartition. It uses BSSubIndexTriShape for partitioned meshes.
	// For simple skinned meshes, we just use the base geometry directly.
	const auto& triShapeData = Util::Adapter::GetTrishapeRuntimeData(bsTriShape);
	const uint32_t vertexCount = triShapeData.vertexCount;
	const uint32_t indexCount = triShapeData.triangleCount * 3;

	auto* rendererData = Util::Adapter::GetGeometryRuntimeData(bsTriShape).rendererData;
	if (!rendererData)
		return false;
		
	m_VertexDesc = rendererData->vertexDesc;

	m_IndexBuffers.reserve(1);
	m_GeometryEntries.reserve(1);
	m_GeometryPartitionIndices.reserve(1);

	// Dismembered shapes draw a custom index buffer instead; Update follows it when it changes.
	m_CustomIndexBuffer = Util::Adapter::GetCustomIndexBuffer(bsTriShape);

	auto indexBuffer = m_CustomIndexBuffer ? CreateIndexBuffer(m_CustomIndexBuffer) : CreateIndexBuffer(rendererData);
	if (!indexBuffer.m_Buffer) {
		logger::warn("SkinnedMesh::BuildSkinned - Failed to create index buffer for {}, skipping.", m_Name);
		return false;
	}

	const nvrhi::Format vertexFormat = positionFormat != nvrhi::Format::UNKNOWN ? positionFormat : Util::Geometry::GetVertexPositionFormat(rendererData->vertexDesc);

	// Segmented skins draw only the engine's enabled segment ranges: hidden body parts under armor, and the
	// dismemberment caps (neck gore) that stay disabled until a limb is cut.
	if (auto* segmentData = Util::Adapter::GetSegmentData(bsTriShape)) {
		m_IndexBuffers.emplace_back(std::move(indexBuffer));

		m_IsSegmented = true;
		m_SegmentVertexBuffer = vertexBuffer;
		m_SegmentVertexStride = vertexStride;
		m_SegmentVertexFormat = vertexFormat;

		Util::Geometry::CollectSegmentRanges(segmentData, triShapeData.triangleCount, false, m_SegmentRanges);
		RebuildSegmentGeometry();

		// A fully hidden skin is still valid; its ranges come back through Update.
		return true;
	}

	const auto geometryIndex = AllocateGeometryIndex();
	if (geometryIndex == UINT16_MAX)
		return false;

	auto& emplacedIndexBuffer = m_IndexBuffers.emplace_back(std::move(indexBuffer));
	m_GeometryEntries.push_back({ MakeGeometryDesc(emplacedIndexBuffer.m_Buffer, emplacedIndexBuffer.m_Offset, indexCount, vertexBuffer, 0, vertexStride, vertexCount, GetMeshIndex(), vertexFormat), geometryIndex });
	m_GeometryPartitionIndices.push_back(0);
#endif
	return !m_GeometryEntries.empty();
}

void SkinnedMesh::SetSkinningBufferStates(nvrhi::ICommandList* commandList, bool writing)
{
	if (m_FloatPositionBuffer) {
		commandList->setBufferState(m_FloatPositionBuffer, writing
			? nvrhi::ResourceStates::UnorderedAccess
			: nvrhi::ResourceStates::ShaderResource | nvrhi::ResourceStates::AccelStructBuildInput);
	}

	if (writing)
		commandList->setBufferState(m_VertexBuffer.m_Buffer, nvrhi::ResourceStates::ShaderResource);

	commandList->setBufferState(m_LiveVertexBuffer, writing
		? nvrhi::ResourceStates::UnorderedAccess
		: nvrhi::ResourceStates::ShaderResource | nvrhi::ResourceStates::AccelStructBuildInput);
	commandList->setBufferState(m_PrevPositionBuffer, writing
		? nvrhi::ResourceStates::UnorderedAccess
		: nvrhi::ResourceStates::ShaderResource);
}

void SkinnedMesh::Suspend()
{
	BaseMesh::Suspend();
	m_RasterSkipped = true;
}

void SkinnedMesh::Update(nvrhi::ICommandList* commandList)
{
	BaseMesh::Update(commandList);

	const auto& geometryData = Util::Adapter::GetGeometryRuntimeData(m_BSTriShape);
	(void)geometryData;

	auto skinData = Util::Adapter::GetSkinData(m_BSTriShape);

	m_ResetHistory = m_RasterSkipped;
	m_RasterSkipped = false;
	bool poseChanged = false;

	// Copies the current pose; returns false when the skin has no bones.
	auto copyBoneWorlds = [&]() {
		if (skinData.numBones == 0)
			return false;

		if (m_BoneWorlds.size() != skinData.numBones) {
			m_BoneWorlds.resize(skinData.numBones);
			InitSkinToBones(m_BSTriShape);
			poseChanged = true;
		}

		for (uint32_t i = 0; i < skinData.numBones; i++) {
			NiTransformPacked bone;
			Util::Math::PackNiTransform(*skinData.boneWorldTransforms[i], bone);

			// Per-bone scales (race and weight morphs) scale the bone in its own space, R * diag(S), as the
			// engine's bone matrix pass does when the scale x is above 0.5.
			if (skinData.boneScales) {
				const float* scale = skinData.boneScales + 4ull * i;
				if (scale[0] > 0.5f) {
					for (float4* row : { &bone.Rot0_Scale, &bone.Rot1, &bone.Rot2 }) {
						row->x *= scale[0];
						row->y *= scale[1];
						row->z *= scale[2];
					}
				}
			}

			if (std::memcmp(&m_BoneWorlds[i], &bone, sizeof(bone)) != 0) {
				m_BoneWorlds[i] = bone;
				poseChanged = true;
			}
		}

		const NiTransformPacked prevGeomInv = GetGeometryWorldInverse();
		Util::Math::PackNiTransform(m_BSTriShape->world.Invert(), m_GeomInv_Rot0_Scale, m_GeomInv_Rot1, m_GeomInv_Rot2, m_GeomInv_Translate);

		const NiTransformPacked geomInv = GetGeometryWorldInverse();
		poseChanged |= std::memcmp(&prevGeomInv, &geomInv, sizeof(geomInv)) != 0;
		return true;
	};

#if defined(FALLOUT4)
	if (m_IsSegmented) {
		// Dismemberment swaps in (or kills) a custom index buffer with the cut triangles removed. It has the original index
		// count, so the segment ranges still apply and only the buffer they read from changes.
		if (auto* customIndexBuffer = Util::Adapter::GetCustomIndexBuffer(m_BSTriShape); customIndexBuffer != m_CustomIndexBuffer) {
			auto* rendererData = Util::Adapter::GetGeometryRuntimeData(m_BSTriShape).rendererData;
			auto indexBuffer = customIndexBuffer ? CreateIndexBuffer(customIndexBuffer) : CreateIndexBuffer(rendererData);

			if (indexBuffer.m_Buffer) {
				m_CustomIndexBuffer = customIndexBuffer;
				m_IndexBuffers[0] = std::move(indexBuffer);
				RebuildSegmentGeometry();
				MarkDirty(DirtyFlags::Mesh);
			}
		}

		auto* bypassSubIndexVisibility = Scene::GetSingleton()->g_BypassSubIndexVisibility;
		const bool bypassVisibility = bypassSubIndexVisibility ? *bypassSubIndexVisibility : false;

		m_PendingSegmentRanges.clear();
		Util::Geometry::CollectSegmentRanges(Util::Adapter::GetSegmentData(m_BSTriShape), Util::Adapter::GetTrishapeRuntimeData(m_BSTriShape).triangleCount,
			bypassVisibility, m_PendingSegmentRanges);

		if (m_PendingSegmentRanges != m_SegmentRanges) {
			m_SegmentRanges.swap(m_PendingSegmentRanges);
			RebuildSegmentGeometry();
			MarkDirty(DirtyFlags::Mesh);
		}
	}
#endif

	if (skinData.hasSkin) {
		auto* scene = Scene::GetSingleton();
		const bool isPathTracing = scene->IsPathTracingActive();
		const bool isForceCulled = isPathTracing; // Should also check for kEye and kEnvMap materials

		// The skin frame only advances when the game draws the skin. The raster keeps it out of the game's
		// prepass and the shadow maps CERT renders, so it may never advance; off screen skins still cast sun shadows.
		const bool isRasterCulled = scene->ApplyRasterCull();

		const bool isRasterOnly = isRasterCulled && !scene->GetSceneGraph()->BuildsAccelStructs();

		bool isVisible = isRasterCulled;
		if (isForceCulled && !isVisible)
			isVisible = m_Flags.all(Flags::FirstPerson) || scene->GetSceneGraph()->GetCamera()->NodeInFrustum(m_BSTriShape);

		// Only recompute when the game advanced the animation this frame.
		const auto frameID = skinData.frameID;

		if (isVisible || m_SkinFrameID != frameID) {
			m_SkinFrameID = frameID;

			// The game has no pose changed flag (its frame ID only says the skin was drawn), so the raster compares.
			// One more update after the pose stops brings the previous positions up to date.
			if (copyBoneWorlds() && (!isRasterOnly || poseChanged || !m_PoseSettled)) {
				MarkDirty(DirtyFlags::Skin);
				m_PoseSettled = !poseChanged;
			}
		}

		// Dismember update.
		if (m_Flags.all(Flags::DismemberSkinInstance)) {
			const auto previousVisibility = m_PartitionVisibility;
			Util::Geometry::GetDismemberPartitionVisibility(geometryData.skinInstance, m_PartitionVisibility);

			if (previousVisibility != m_PartitionVisibility)
				MarkDirty(DirtyFlags::Mesh);

			RefreshVisibleGeometryCache();
		}
	}

	// Pre-skin vertex animation (TREE_ANIM sway, dynamic morphs) changed the skinning input.
	// Skipped updates leave changes pending, they are picked up when the skin is posed again.
	if (QueueVertexAnimation(commandList)) {
		MarkDirty(DirtyFlags::Vertex);
		m_PoseSettled = false;

		// Skinning only applies bones on Skin updates; refresh the pose so the new animated positions
		// are skinned rather than written through in model space.
		if (skinData.hasSkin && !m_DirtyFlags.any(DirtyFlags::Skin) && copyBoneWorlds())
			MarkDirty(DirtyFlags::Skin);
	}

	// Queue this mesh for the GPU skinning pass when the pose advanced or its vertices changed.
	if (m_DirtyFlags.any(DirtyFlags::Vertex, DirtyFlags::Skin)) {
		if (auto* skinningPass = Renderer::GetSingleton()->GetRenderGraph()->GetPass<Pass::Skinning>())
			skinningPass->QueueUpdate(m_DirtyFlags.get(), this);
	}
}

#if defined(FALLOUT4)
void SkinnedMesh::RebuildSegmentGeometry()
{
	if (m_IndexBuffers.empty())
		return;

	const auto& indexBuffer = m_IndexBuffers[0];
	const auto& triShapeData = Util::Adapter::GetTrishapeRuntimeData(m_BSTriShape);
	const bool alpha = m_Flags.all(Flags::Alpha);

	eastl::vector<GeometryEntry> entries;
	entries.reserve(m_SegmentRanges.size());

	eastl::vector<bool> reused(m_GeometryEntries.size(), false);

	for (const auto& range : m_SegmentRanges) {
		if (uint64_t(range.start) + uint64_t(range.numTris) * 3u > uint64_t(triShapeData.triangleCount) * 3u)
			continue;

		const uint64_t indexOffset = indexBuffer.m_Offset + static_cast<uint64_t>(range.start) * sizeof(uint16_t);
		const uint32_t indexCount = range.numTris * 3u;

		// Keep the geometry slot of a range that is still drawn.
		uint16_t geometryIndex = UINT16_MAX;
		for (size_t i = 0; i < m_GeometryEntries.size(); i++) {
			const auto& triangles = m_GeometryEntries[i].desc.geometryData.triangles;
			if (!reused[i] && triangles.indexOffset == indexOffset && triangles.indexCount == indexCount) {
				geometryIndex = m_GeometryEntries[i].geometryIndex;
				reused[i] = true;
				break;
			}
		}

		if (geometryIndex == UINT16_MAX)
			geometryIndex = AllocateGeometryIndex();
		if (geometryIndex == UINT16_MAX)
			continue;

		auto desc = MakeGeometryDesc(indexBuffer.m_Buffer, indexOffset, indexCount, m_SegmentVertexBuffer, 0, m_SegmentVertexStride,
			m_VertexCount, GetMeshIndex(), m_SegmentVertexFormat);
		desc.flags = alpha ? nvrhi::rt::GeometryFlags::None : nvrhi::rt::GeometryFlags::Opaque;

		entries.push_back({ desc, geometryIndex });
	}

	auto& meshManager = Scene::GetSingleton()->GetSceneGraph()->GetMeshManager();
	for (size_t i = 0; i < m_GeometryEntries.size(); i++) {
		if (!reused[i] && m_GeometryEntries[i].geometryIndex != UINT16_MAX)
			meshManager->ReleaseGeometryIndex(m_GeometryEntries[i].geometryIndex);
	}

	m_GeometryEntries = eastl::move(entries);

	m_GeometryPartitionIndices.clear();
	for (size_t i = 0; i < m_GeometryEntries.size(); i++)
		m_GeometryPartitionIndices.push_back(i);
}
#endif

bool SkinnedMesh::CreateFloatPositionBuffer(uint32_t vertexCount)
{
	auto device = Renderer::GetSingleton()->GetDevice();
	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

	auto bufferDesc = nvrhi::BufferDesc()
		.setByteSize(2ull * vertexCount * sizeof(float4))
		.setStructStride(sizeof(float4))
		.setCanHaveUAVs(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setIsAccelStructBuildInput(true)
		.setDebugName(std::format("{} (Float Positions)", m_Name.c_str()).c_str());

	m_FloatPositionBuffer = device->createBuffer(bufferDesc);
	if (!m_FloatPositionBuffer)
		return false;

	// Dynamic slot: the skinning pass writes it (UAV), the BLAS and shading read it (SRV).
	m_FloatPositionDescriptor = sceneGraph->GetDynamicVertexReadDescriptors()->m_DescriptorTable->CreateDescriptorHandle(
		nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_FloatPositionBuffer));
	if (!m_FloatPositionDescriptor.IsValid())
		return false;

	device->writeDescriptorTable(sceneGraph->GetDynamicVertexWriteDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_UAV(m_FloatPositionDescriptor.Get(), m_FloatPositionBuffer));
	device->writeDescriptorTable(sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_SRV(m_FloatPositionDescriptor.Get(), m_FloatPositionBuffer));
	return true;
}

bool SkinnedMesh::CreateAnimatedPositionBuffer()
{
	auto device = Renderer::GetSingleton()->GetDevice();
	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

	const uint32_t slot = GetSkinningSlot();

	auto animatedPositionBufferDesc = nvrhi::BufferDesc()
		.setByteSize(sizeof(float4) * m_VertexCount)
		.setStructStride(sizeof(float4))
		.setCanHaveUAVs(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setDebugName(std::format("{} (Animated Position Buffer)", m_Name.c_str()).c_str());

	m_AnimatedPositionBuffer = device->createBuffer(animatedPositionBufferDesc);
	if (!m_AnimatedPositionBuffer)
		return false;

	// Skinning reads the animated positions; VertexAnimation writes them.
	device->writeDescriptorTable(sceneGraph->GetAnimatedPositionDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_SRV(slot, m_AnimatedPositionBuffer));
	device->writeDescriptorTable(sceneGraph->GetAnimatedPositionWriteDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_UAV(slot, m_AnimatedPositionBuffer));
	return true;
}

bool SkinnedMesh::QueueVertexAnimation(nvrhi::ICommandList* commandList)
{
	if (!m_AnimatedPositionBuffer)
		return false;

	VertexAnimationData data{};
	data.Index = GetSkinningSlot();
	data.VertexCount = m_VertexCount;
	data.Flags = VertexAnimation::Flags::SkinnedOutput;

	const uint64_t vertexDescRaw = GetVertexDescRaw();
	std::memcpy(&data.VertexDesc, &vertexDescRaw, sizeof(uint64_t));

	bool changed = UpdateAnimationSource(commandList);

	if (AsDynamicMesh()) {
		data.Flags |= VertexAnimation::Flags::DynamicSource;
		data.DynamicIndex = GetDynamicIndex();
	}

	if (m_IsTreeAnim) {
		data.Flags |= VertexAnimation::Flags::TreeAnim;
		const bool treeAnimChanged = m_TreeAnim.Update(Util::Adapter::GetGeometryRuntimeData(m_BSTriShape).shaderProperty, data.Params);
		changed = changed || treeAnimChanged;
	}

	if (!changed)
		return false;

	auto* animationPass = Renderer::GetSingleton()->GetRenderGraph()->GetPass<Pass::VertexAnimation>();
	if (!animationPass)
		return false;

	animationPass->QueueUpdate(this, data);
	return true;
}

void SkinnedMesh::RefreshVisibleGeometryCache()
{
	m_VisibleGeometryEntries.clear();
	m_VisibleGeometrySourceIndices.clear();

	m_VisibleGeometryEntries.reserve(m_GeometryEntries.size());
	m_VisibleGeometrySourceIndices.reserve(m_GeometryEntries.size());

	for (size_t i = 0; i < m_GeometryEntries.size(); ++i) {
		const auto partitionIndex = (i < m_GeometryPartitionIndices.size()) ? m_GeometryPartitionIndices[i] : i;
		if (partitionIndex >= m_PartitionVisibility.size() || m_PartitionVisibility[partitionIndex] == 0)
			continue;

		m_VisibleGeometryEntries.push_back(m_GeometryEntries[i]);
		m_VisibleGeometrySourceIndices.push_back(i);
	}
}

void SkinnedMesh::CollectOwnedBuffers(OwnedBufferStats& stats) const
{
	stats.skinnedMeshCount++;
	if (m_LiveVertexBuffer) {
		stats.skinnedLiveVertexBytes += m_LiveVertexBuffer->getDesc().byteSize;
	}
	if (m_PrevPositionBuffer) {
		stats.skinnedPrevPositionBytes += m_PrevPositionBuffer->getDesc().byteSize;
	}
	if (m_AnimatedPositionBuffer) {
		stats.animatedPositionBytes += m_AnimatedPositionBuffer->getDesc().byteSize;
	}
}
