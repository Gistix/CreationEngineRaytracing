#include "Core/Mesh/SubIndexSegmentMesh.h"
#include "Core/Mesh/SubIndexMesh.h"
#include "Renderer.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Types/RE/RE.h"
#include "Util.h"
#include "interop/Triangle.hlsli"

SubIndexSegmentMesh::SubIndexSegmentMesh(SubIndexMesh* manager, RE::BSSubIndexTriShape* parent, uint32_t start, uint32_t numTris)
{
	m_BSTriShape = nullptr;
	m_Type = Type::SubIndex;
	m_Name = std::format("{} [start={} tris={}]", MakeDebugName(parent).c_str(), start, numTris).c_str();

	m_Manager = manager;
	m_Start = start;
	m_NumTris = numTris;

	m_VertexDesc = manager->GetVertexDesc();

	const uint16_t vertexStride = Util::Geometry::GetStoredVertexSize(m_VertexDesc);
	const nvrhi::Format vertexFormat = Util::Geometry::GetVertexPositionFormat(m_VertexDesc);
	const auto& triShapeData = Util::Adapter::GetTrishapeRuntimeData(parent);

	const auto& indexBuffer = manager->GetIndexBuffer();
	const auto& vertexBuffer = manager->GetVertexBuffer();

	const uint64_t indexOffset = indexBuffer.m_Offset + static_cast<uint64_t>(start) * sizeof(uint16_t);
	const uint64_t vertexOffset = vertexBuffer.m_Offset;

	const auto geometryIndex = AllocateGeometryIndex();
	if (geometryIndex == UINT16_MAX)
		return;

	m_GeometryEntries.push_back({ MakeGeometryDesc(
		indexBuffer.m_Buffer, indexOffset, numTris * 3u,
		vertexBuffer.m_Buffer, vertexOffset, vertexStride, triShapeData.vertexCount,
		manager->GetMeshIndex(), vertexFormat), geometryIndex });

	m_Material = manager->GetMaterial();
	m_IsReady = m_Material != nullptr;
}

SubIndexSegmentMesh::~SubIndexSegmentMesh()
{
	// Prevents the original mesh index from being released by the segments
	m_MeshIndex = UINT16_MAX;
}


uint16_t SubIndexSegmentMesh::GetIndexID(size_t geometryIndex) const
{
	return m_Manager->GetIndexID(geometryIndex);
}

uint16_t SubIndexSegmentMesh::GetVertexID() const
{
	return m_Manager->GetVertexID();
}

void SubIndexSegmentMesh::SetSubIndexHidden(bool subIndexHidden)
{
	const bool wasSubIndexHidden = m_State.any(State::SubIndexHidden);

	m_State.set(subIndexHidden, State::SubIndexHidden);

	if (wasSubIndexHidden != subIndexHidden)
		MarkDirty(DirtyFlags::Visibility);
}

void SubIndexSegmentMesh::SyncFrom(const SubIndexMesh* manager)
{
	m_Properties = manager->GetProperties();
	m_WorldBound = manager->GetWorldBound();
	m_World = manager->GetWorld();

	m_Transform = manager->GetTransform();
	m_PrevTransform = manager->GetPrevTransform();

	m_MeshIndex = manager->GetMeshIndex();

	// The manager re-acquires its material when the game replaces it (and marks itself Mesh dirty, inherited below)
	if (m_Material != manager->GetMaterial())
		m_Material = manager->GetMaterial();

	// BaseMesh::Update only syncs the opaque flag on the manager, which owns no geometry. Segment descs are
	// built opaque, so without this alpha-tested segments never run any-hit.
	const bool alpha = m_Properties.IsAlpha();
	if (m_Flags.all(Flags::Alpha) != alpha) {
		m_Flags.set(alpha, Flags::Alpha);

		for (auto& entry : m_GeometryEntries)
			entry.desc.flags = alpha ? nvrhi::rt::GeometryFlags::None : nvrhi::rt::GeometryFlags::Opaque;

		MarkDirty(DirtyFlags::Alpha);
	}

	SetAlphaHidden(m_Properties.IsFullyTransparent());

	// Inherit flags set in the parent
	MarkDirty(manager->GetDirtyFlags().get());

	m_NeedsPrevInit = false;
}