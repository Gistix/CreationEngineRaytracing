#include "Core/Mesh/MergedInstanceMesh.h"
#include "Core/MeshManager.h"
#include "Pass/Raytracing/Common/VertexAnimation.h"
#include "Renderer/RenderNode.h"
#include "Renderer.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Util.h"
#include "Types.h"
#include "Types/RE/RE.h"

using namespace DirectX;

namespace
{
	DirectX::XMMATRIX BuildInstanceMatrix(const DirectX::XMMATRIX& a_shapeLocal, const RE::GrassInstanceData& a_record, bool a_uniformScale)
	{
		const float heightScale = static_cast<float>(a_record.heightScale);
		const float3 scaleMask = a_uniformScale ? float3(1.0f, 1.0f, 1.0f) : float3(0.0f, 0.0f, 1.0f);
		const float3 axisScale = heightScale * scaleMask + float3(1.0f, 1.0f, 1.0f);

		const float3 row0(a_record.rot1.x, a_record.rot1.y, a_record.rot1.z);
		const float3 row1(a_record.rot2.y, a_record.rot2.z, a_record.rot3.x);
		const float3 row2(a_record.rot3.z, a_record.rot2.x, a_record.rot3.y);
		const float3 translation(a_record.position.x, a_record.position.y, a_record.position.z);

		float3x4 instanceTransform(
			row0.x * axisScale.x, row0.y * axisScale.y, row0.z * axisScale.z, translation.x,
			row1.x * axisScale.x, row1.y * axisScale.y, row1.z * axisScale.z, translation.y,
			row2.x * axisScale.x, row2.y * axisScale.y, row2.z * axisScale.z, translation.z);

		// XMLoadFloat3x4 and GetXMFromNiTransform load transposed affine matrices (translation in r[3]),
		// so applying instanceTransform first and a_shapeLocal second is XMMatrixMultiply(instance, shapeLocal).
		return XMMatrixMultiply(XMLoadFloat3x4(&instanceTransform), a_shapeLocal);
	}
}

MergedInstanceMesh::MergedInstanceMesh(
	RE::BSTriShape* a_sourceShape,
	const eastl::vector<RE::GrassInstanceData>& a_instances,
	bool a_uniformScale,
	[[maybe_unused]] nvrhi::ICommandList* a_commandList)
{
	m_Name = MakeDebugName(a_sourceShape);
	m_BSTriShape = a_sourceShape;
	m_Type = Type::MergedInstance;

	const auto& geometryData = Util::Adapter::GetGeometryRuntimeData(a_sourceShape);
	auto* rendererData = geometryData.rendererData;
	if (!rendererData) {
		logger::warn("MergedInstanceMesh - No renderer data for {}", m_Name);
		return;
	}

	const auto& triShapeData = Util::Adapter::GetTrishapeRuntimeData(a_sourceShape);
	if (!ValidateCounts(triShapeData.triangleCount, triShapeData.vertexCount))
		return;

	if (a_instances.empty())
		return;

	m_VertexDesc = rendererData->vertexDesc;
#if defined(FALLOUT4)
	// The shape's constructor stores the instance stride in the position offset bits, positions are always at 0
	m_VertexDesc.desc &= ~0xF0ull;
#endif

	m_IndexBuffer = CreateIndexBuffer(rendererData);
	m_VertexBuffer = CreateVertexBuffer(rendererData);
	if (!m_IndexBuffer.m_Buffer || !m_VertexBuffer.m_Buffer) {
		logger::warn("MergedInstanceMesh - No GPU index/vertex buffer for {}", m_Name);
		return;
	}

	const uint16_t stride = Util::Geometry::GetStoredVertexSize(m_VertexDesc);

	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();
	auto* meshManager = sceneGraph->GetMeshManager().get();

	const uint32_t count = static_cast<uint32_t>(a_instances.size());
	const uint32_t transformBase = meshManager->AllocateInstanceTransforms(count);
	if (transformBase == UINT32_MAX) {
		logger::warn("MergedInstanceMesh - Instance transform pool exhausted for {} ({} instances)", m_Name, count);
		return;
	}

	const auto shapeLocal = Util::Math::GetXMFromNiTransform(a_sourceShape->local);

	float3 boundMin(std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max());
	float3 boundMax(-std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max());

#if defined(FALLOUT4)
	float maxScale = 0.0f;
#endif

	for (uint32_t i = 0; i < count; ++i)
	{
		const auto world = BuildInstanceMatrix(shapeLocal, a_instances[i], a_uniformScale);

		float3x4 xf;
		XMStoreFloat3x4(&xf, world);
		meshManager->WriteInstanceTransform(transformBase + i, xf, xf);

#if defined(FALLOUT4)
		for (const auto& axis : { world.r[0], world.r[1], world.r[2] })
			maxScale = std::max(maxScale, XMVectorGetX(XMVector3Length(axis)));
#endif

		const float3 fp(xf._14, xf._24, xf._34);
		boundMin = float3(std::min(boundMin.x, fp.x), std::min(boundMin.y, fp.y), std::min(boundMin.z, fp.z));
		boundMax = float3(std::max(boundMax.x, fp.x), std::max(boundMax.y, fp.y), std::max(boundMax.z, fp.z));
	}

	m_InstanceTransformBase = transformBase;
	m_InstanceCount = count;
	m_VertexCount = triShapeData.vertexCount;
	m_TriangleCount = triShapeData.triangleCount;

	if (!AllocateMeshIndex()) {
		logger::warn("MergedInstanceMesh - Mesh slot pool exhausted for {}", m_Name);
		return;
	}

	if (!CreateGroupGeometry(a_sourceShape, stride)) {
		logger::warn("MergedInstanceMesh - Failed to create grass group geometry for {}", m_Name);
		return;
	}

	CreateMaterial();

	// Pad the bounds by the blade radius (the group AABB is only used for culling).
#if defined(FALLOUT4)
	// The world bound radius can be 1 here, and leaves out the instance scale
	const auto& modelBound = a_sourceShape->modelBound;
	const float bladeRadius = (modelBound.center.Length() + Util::Adapter::GetNiBoundRadius(modelBound)) * maxScale;
#else
	const float bladeRadius = Util::Adapter::GetNiBoundRadius(a_sourceShape->worldBound);
#endif
	m_WorldBound.center = RE::NiPoint3(
		(boundMin.x + boundMax.x) * 0.5f,
		(boundMin.y + boundMax.y) * 0.5f,
		(boundMin.z + boundMax.z) * 0.5f);
	const float3 extent = boundMax - boundMin;
	Util::Adapter::SetNiBoundRadius(m_WorldBound, std::sqrt(extent.x * extent.x + extent.y * extent.y + extent.z * extent.z) * 0.5f + bladeRadius);

	m_Transform = Constants::kIdentityTransform;
	m_PrevTransform = Constants::kIdentityTransform;
	m_World = RE::NiTransform();
	m_NeedsPrevInit = false;
	m_IsReady = m_Material != nullptr;
}

MergedInstanceMesh::~MergedInstanceMesh()
{
	if (m_InstanceTransformBase != UINT32_MAX)
		Scene::GetSingleton()->GetSceneGraph()->GetMeshManager()->ReleaseInstanceTransforms(m_InstanceTransformBase, m_InstanceCount);
}

bool MergedInstanceMesh::CreateGroupGeometry(RE::BSTriShape* a_sourceShape, uint16_t a_vertexStride)
{
	auto device = Renderer::GetSingleton()->GetDevice();
	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

	const uint64_t groupVertexCount = static_cast<uint64_t>(m_InstanceCount) * m_VertexCount;
	const uint64_t groupIndexCount = static_cast<uint64_t>(m_InstanceCount) * m_TriangleCount * 3;
	if (groupVertexCount > UINT32_MAX || groupIndexCount > UINT32_MAX)
		return false;

	// Swayed positions: blade-space current and previous blocks (shading, motion vectors), then a
	// group-space block the BLAS traces without per-instance transforms.
	auto windBufferDesc = nvrhi::BufferDesc()
		.setByteSize(3ull * groupVertexCount * sizeof(float4))
		.setStructStride(sizeof(float4))
		.setCanHaveUAVs(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setIsAccelStructBuildInput(true)
		.setDebugName(std::format("{} - Grass Wind Positions", m_Name.c_str()));

	m_WindPositionBuffer = device->createBuffer(windBufferDesc);
	if (!m_WindPositionBuffer)
		return false;

	// Blade indices replicated per instance (offset by instance * V), written once on the GPU.
	auto indexBufferDesc = nvrhi::BufferDesc()
		.setByteSize(groupIndexCount * sizeof(uint32_t))
		.setCanHaveRawViews(true)
		.setCanHaveUAVs(true)
		.enableAutomaticStateTracking(nvrhi::ResourceStates::ShaderResource)
		.setIsAccelStructBuildInput(true)
		.setDebugName(std::format("{} - Grass Group Indices", m_Name.c_str()));

	m_GroupIndexBuffer = device->createBuffer(indexBufferDesc);
	if (!m_GroupIndexBuffer)
		return false;

	// Dynamic slot: the read entry is unused for grass, the live SRV feeds shading, the UAV feeds VertexAnimation.
	m_DynamicDescriptor = sceneGraph->GetDynamicVertexReadDescriptors()->m_DescriptorTable->CreateDescriptorHandle(
		nvrhi::BindingSetItem::StructuredBuffer_SRV(0, m_WindPositionBuffer));
	if (!m_DynamicDescriptor.IsValid())
		return false;

	device->writeDescriptorTable(sceneGraph->GetDynamicVertexWriteDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_UAV(m_DynamicDescriptor.Get(), m_WindPositionBuffer));
	device->writeDescriptorTable(sceneGraph->GetDynamicVertexDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::StructuredBuffer_SRV(m_DynamicDescriptor.Get(), m_WindPositionBuffer));

	// VertexAnimation reads the native blade vertices (position + color) through the copy table and writes the
	// expanded indices through the (otherwise unused) vertex write slot.
	const uint32_t vertexSlot = m_VertexBuffer.m_Descriptor.Get();
	const uint64_t nativeBytes = static_cast<uint64_t>(m_VertexCount) * a_vertexStride;
	device->writeDescriptorTable(sceneGraph->GetVertexCopyDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::RawBuffer_SRV(vertexSlot, m_VertexBuffer.m_Buffer, nvrhi::BufferRange(m_VertexBuffer.m_Offset, nativeBytes)));
	device->writeDescriptorTable(sceneGraph->GetVertexWriteDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::RawBuffer_UAV(vertexSlot, m_GroupIndexBuffer));

	// The native blade indices get their own vertex-table slot so the copy table can expose them as well.
	m_IndexCopyDescriptor = sceneGraph->GetVertexDescriptors()->m_DescriptorTable->CreateDescriptorHandle(
		nvrhi::BindingSetItem::RawBuffer_SRV(0, m_IndexBuffer.m_Buffer));
	if (!m_IndexCopyDescriptor.IsValid())
		return false;

	device->writeDescriptorTable(sceneGraph->GetVertexCopyDescriptors()->m_DescriptorTable,
		nvrhi::BindingSetItem::RawBuffer_SRV(m_IndexCopyDescriptor.Get(), m_IndexBuffer.m_Buffer));

	// One geometry for the whole group: group-space positions, no per-instance transforms.
	const uint16_t geometryIndex = AllocateGeometryIndex();
	if (geometryIndex == UINT16_MAX)
		return false;

	GeometryEntry entry;
	entry.desc = MakeGeometryDesc(
		m_GroupIndexBuffer, 0, static_cast<uint32_t>(groupIndexCount),
		m_WindPositionBuffer, 2ull * groupVertexCount * sizeof(float4), static_cast<uint16_t>(sizeof(float4)),
		static_cast<uint32_t>(groupVertexCount),
		nullptr, 0,
		nvrhi::Format::RGB32_FLOAT);
	entry.desc.geometryData.triangles.indexFormat = nvrhi::Format::R32_UINT;
	entry.desc.transformBuffer = nullptr;
	entry.desc.useTransform = false;
	entry.geometryIndex = geometryIndex;
	m_GeometryEntries.push_back(entry);

	XMStoreFloat3x4(&m_InverseShapeLocal, Util::Math::GetXMFromNiTransform(a_sourceShape->local.Invert()));

	// Wind inputs that depend on the source shape are fixed for the group's lifetime; cache them so the
	// per-frame update never dereferences the shape (it can be destroyed before the group is retired).
	m_WavePeriod = Util::Adapter::GetGrassWavePeriod(Util::Adapter::GetGeometryRuntimeData(a_sourceShape).shaderProperty);

#if defined(SKYRIM)
	// Vanilla WindVector.xy: world +Y in the shape's model space (inverse world rotation), z dropped.
	const auto& world = a_sourceShape->world;
	RE::NiPoint3 windDirection = world.rotate.Transpose() * RE::NiPoint3(0.0f, 1.0f, 0.0f);
	windDirection.Unitize();
	windDirection.z = 0.0f;

	// Displacement happens before the shape-local transform; express it in the instance pool's output space.
	const auto& local = a_sourceShape->local;
	const RE::NiPoint3 windPool = (local.rotate * windDirection) * local.scale;
	m_WindDirection = float3(windPool.x, windPool.y, windPool.z);
#elif defined(FALLOUT4)
	const auto shapeLocal = Util::Math::GetXMFromNiTransform(a_sourceShape->local);
	XMStoreFloat3(&m_WindAxisX, XMVector3TransformNormal(g_XMIdentityR0, shapeLocal));
	XMStoreFloat3(&m_WindAxisY, XMVector3TransformNormal(g_XMIdentityR1, shapeLocal));
#endif
	return true;
}

BaseMesh::ShadingGeometry MergedInstanceMesh::GetShadingGeometry() const
{
	return {
		m_VertexCount,
		m_TriangleCount,
		static_cast<uint32_t>(m_IndexBuffer.m_Offset),
		static_cast<uint32_t>(m_VertexBuffer.m_Offset)
	};
}

uint16_t MergedInstanceMesh::GetMeshDataFlags() const
{
	return m_WindPositionBuffer ? static_cast<uint16_t>(MeshDataFlags::WindPositions) : 0;
}

MergedInstanceMesh::WindFrame MergedInstanceMesh::GetWindFrame()
{
	WindFrame frame{};
#if defined(SKYRIM)
	Util::Adapter::GetGrassWindParams(frame.strength, frame.timerScale);
#elif defined(FALLOUT4)
	// Vanilla sway: (wave + 1) * (max - min) / 2 + min
	const auto wind = Util::Adapter::GetGrassWindParams();
	frame.strength = (wind.speedMax - wind.speedMin) * 0.5f;
	frame.offset = (wind.speedMax + wind.speedMin) * 0.5f;
	frame.frequency = wind.frequency;
	frame.direction = float2(std::cos(wind.angle), std::sin(wind.angle));
	frame.timerScale = wind.timerScale;
#endif
	frame.cameraPosition = Util::Adapter::GetCameraEyePosition();

	// Raster fades grass out past fGrassStartFadeDistance + fGrassFadeRange.
	const auto& iniSettings = Scene::GetSingleton()->m_INISettings;
	frame.maxDistance = iniSettings.grassStartFadeDistance + iniSettings.grassFadeRange;
	return frame;
}

void MergedInstanceMesh::UpdateWind(const WindFrame& a_frame)
{
	if (!m_WindPositionBuffer)
		return;

	auto* animationPass = Renderer::GetSingleton()->GetRenderGraph()->GetPass<Pass::VertexAnimation>();
	if (!animationPass)
		return;

	const float windStrength = a_frame.strength;
	const float windTimer = a_frame.timerScale * m_WavePeriod;

	// Skip the wind (and the refit) beyond the grass fade distance.
	const float boundDistance = a_frame.cameraPosition.GetDistance(m_WorldBound.center) - Util::Adapter::GetNiBoundRadius(m_WorldBound);
	const bool inRange = (windStrength > 0.0f || a_frame.offset > 0.0f) && boundDistance < a_frame.maxDistance;

	// Leaving range still needs one evaluation (zero wind) so the positions settle back to the rest pose.
	if (!inRange && !m_WindActive && !m_NeedsWindInit)
		return;

	const float prevTimer = m_NeedsWindInit ? windTimer : m_PrevWindTimer;
	m_PrevWindTimer = windTimer;
	m_WindActive = inRange;
	m_NeedsWindInit = false;

	GrassWindData data{};
	data.Index = m_VertexBuffer.m_Descriptor.Get();
	data.DynamicIndex = m_DynamicDescriptor.Get();
	data.VertexCount = m_VertexCount;
	data.InstanceCount = m_InstanceCount;
	data.InstanceTransformBase = m_InstanceTransformBase;
	data.TriangleCount = m_TriangleCount;
	data.IndexSlot = m_IndexCopyDescriptor.Get();
	data.IndexByteOffset = static_cast<uint32_t>(m_IndexBuffer.m_Offset);
	data.Flags = m_NeedsIndexInit ? GrassWind::Flags::WriteIndices : 0u;
	m_NeedsIndexInit = false;

	const uint64_t vertexDescRaw = GetVertexDescRaw();
	std::memcpy(&data.VertexDesc, &vertexDescRaw, sizeof(uint64_t));

#if defined(FALLOUT4)
	m_WindDirection = m_WindAxisX * a_frame.direction.x + m_WindAxisY * a_frame.direction.y;
#endif

	data.Wind = float4(m_WindDirection.x, m_WindDirection.y, m_WindDirection.z, inRange ? windStrength : 0.0f);
	data.Timers = float4(windTimer, inRange ? prevTimer : windTimer, a_frame.frequency, inRange ? a_frame.offset : 0.0f);
	data.InverseShapeLocal = m_InverseShapeLocal;

	animationPass->QueueGrassUpdate(this, data);

	MarkDirty(DirtyFlags::Vertex);
}

void MergedInstanceMesh::CollectOwnedBuffers(OwnedBufferStats& stats) const
{
	if (!m_WindPositionBuffer)
		return;

	stats.grassWindMeshCount++;
	stats.grassWindPositionBytes += m_WindPositionBuffer->getDesc().byteSize;
	if (m_GroupIndexBuffer)
		stats.grassWindPositionBytes += m_GroupIndexBuffer->getDesc().byteSize;
}

void MergedInstanceMesh::Update([[maybe_unused]] nvrhi::ICommandList* a_commandList)
{
	if (!m_BSTriShape)
		return;

	m_Properties.Update(m_BSTriShape, m_Flags.all(Flags::Eyes));
	WriteProperties();

	// Per-blade transforms live in the grass transform pool; the mesh transform stays identity.
	m_World = RE::NiTransform();
	m_Transform = Constants::kIdentityTransform;
	m_PrevTransform = Constants::kIdentityTransform;
	m_NeedsPrevInit = false;

	WriteTransform();

	const bool prevAlpha = m_Flags.all(Flags::Alpha);
	const bool alpha = m_Properties.IsAlpha();
	if (prevAlpha != alpha)
	{
		m_Flags.set(alpha, Flags::Alpha);

		for (auto& entry : m_GeometryEntries)
			entry.desc.flags = alpha ? nvrhi::rt::GeometryFlags::None : nvrhi::rt::GeometryFlags::Opaque;

		MarkDirty(DirtyFlags::Alpha);
	}

	UpdateMaterial();
}
