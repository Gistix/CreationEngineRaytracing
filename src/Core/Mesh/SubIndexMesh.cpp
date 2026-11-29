#include "Core/Mesh/SubIndexMesh.h"
#include "Core/Mesh/SubIndexSegmentMesh.h"
#include "Renderer.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Types/RE/RE.h"
#include "interop/Triangle.hlsli"
#include "Util.h"

SubIndexMesh::SubIndexMesh(RE::BSSubIndexTriShape* triShape)
{
	m_BSTriShape = triShape;
	m_Name = MakeDebugName(triShape);
	m_Type = Type::SubIndex;

	const auto& geometryData = Util::Adapter::GetGeometryRuntimeData(triShape);
	auto* rendererData = geometryData.rendererData;
	if (!rendererData) {
		logger::warn("SubIndexMesh::SubIndexMesh - No renderer data for {}", m_Name);
		return;
	}

	const auto& triShapeData = Util::Adapter::GetTrishapeRuntimeData(triShape);
	if (!ValidateCounts(triShapeData.triangleCount, triShapeData.vertexCount)) {
		logger::error("SubIndexMesh::SubIndexMesh - Failed to validate Triangle Count: {}, Vertex Count: {}",
			triShapeData.triangleCount, triShapeData.vertexCount);
		return;
	}

	m_VertexDesc = rendererData->vertexDesc;

	m_IndexBuffer = CreateIndexBuffer(rendererData);
	if (!m_IndexBuffer.m_Buffer)
		return;

	m_VertexBuffer = CreateVertexBuffer(rendererData);
	if (!m_VertexBuffer.m_Buffer)
		return;

	if (!AllocateMeshIndex())
		return;

	CreateMaterial();
	m_IsReady = m_Material != nullptr;
}

#if defined(FALLOUT4)
void SubIndexMesh::CollectSegmentRangesFO4(RE::BSSubIndexTriShape* a_shape, uint32_t a_triangleCount, bool a_bypassVisibility)
{
	const auto* data = a_shape->segmentData;

	// No segment data: the engine draws the whole shape.
	if (!data || !data->segments || data->totalNumSegments == 0) {
		m_SegmentRanges.push_back({ 0u, a_triangleCount, true });
		return;
	}

	// Mirrors BSGeometrySegmentData::UpdateDrawData and AddSegmentToDrawDataIfEnabled without touching the
	// engine's draw data.
	auto addSegment = [&](auto& self, uint32_t a_index) -> void {
		if (a_index >= data->totalNumSegments)
			return;

		const auto& segment = data->segments[a_index];
		if (!a_bypassVisibility && (segment.disabledCount != 0 || segment.numPrimitives == 0)) {
			const uint32_t end = std::min(a_index + 1 + segment.childCount, data->totalNumSegments);
			for (uint32_t child = a_index + 1; child < end; child++)
				self(self, child);
			return;
		}

		if (segment.numPrimitives != 0)
			m_SegmentRanges.push_back({ segment.startIndex, segment.numPrimitives, true });
	};

	const auto* segmentStartIndex = data->sharedData ? data->sharedData->segmentStartIndex : nullptr;

	for (uint32_t i = 0; i < data->numSegments; i++) {
		const uint32_t topLevel = (i == data->segToZeroMap) ? 0u : i;
		const uint32_t index = segmentStartIndex ? segmentStartIndex[topLevel] : topLevel;
		addSegment(addSegment, index);
	}
}
#endif

void SubIndexMesh::SetHidden(bool hidden)
{
	BaseMesh::SetHidden(hidden);

	// Propagate to segments
	for (auto& seg : m_Segments) {
		seg->SetHidden(hidden);
	}
}

void SubIndexMesh::Update(nvrhi::ICommandList* commandList)
{
	BaseMesh::Update(commandList);

	auto* triShape = m_BSTriShape;
	auto* subIndexShape = Util::Adapter::AsSubIndexTriShape(triShape);
	if (!subIndexShape)
		return;

	auto* bypassSubIndexVisibility = Scene::GetSingleton()->g_BypassSubIndexVisibility;
	const bool bypassVisibility = bypassSubIndexVisibility ? *bypassSubIndexVisibility : false;

	const auto& triShapeData = Util::Adapter::GetTrishapeRuntimeData(triShape);

	for (auto& seg : m_Segments) {
		seg->SyncFrom(this);
	}

	m_SegmentRanges.clear();

#if defined(SKYRIM)
	const auto& runtimeData = subIndexShape->GetSubIndexedTrishapeRuntimeData();
	for (size_t i = 0; i < runtimeData.numSegments; i++) {
		const auto& segment = runtimeData.segmentData[i];

		const bool firstSegment = (i == 0);

		const uint32_t start = segment.index;
		const uint32_t numTris = (firstSegment ? segment.numTris : segment.unkTriCount);
		const uint8_t flags = (firstSegment ? segment.flags : segment.unkFlags);

		m_SegmentRanges.push_back({ start, numTris, bypassVisibility || (flags != 0u) });
	}
#elif defined(FALLOUT4)
	CollectSegmentRangesFO4(subIndexShape, triShapeData.triangleCount, bypassVisibility);
#endif

	m_VisitedKeys.clear();
	if (m_VisitedKeys.bucket_count() < m_SegmentRanges.size())
		m_VisitedKeys.reserve(m_SegmentRanges.size());

	for (size_t i = 0; i < m_SegmentRanges.size(); i++) {
		const auto [start, numTris, visible] = m_SegmentRanges[i];

		if (numTris == 0)
			continue;

		const uint64_t end = uint64_t(start) + uint64_t(numTris) * 3u;
		if (end > uint64_t(triShapeData.triangleCount) * 3u) {
			logger::warn("SubIndexMesh::Update - Segment {} index {} exceeds the maximum of {}", i, end, triShapeData.triangleCount * 3u);
			continue;
		}

		const uint64_t key = MakeSegmentKey(start, numTris);
		m_VisitedKeys.insert(key);

		auto it = m_SegmentMap.find(key);
		if (it == m_SegmentMap.end()) {
			// New segment: create only if currently visible. Hidden segments
			// (e.g. engine flag = 0) don't need an entry — when the flag flips
			// on, a future Update will see a missing key and create it then.
			if (visible)
				CreateSegment(start, numTris);
		} else {
			// Existing segment: just toggle its SubIndexHidden flag.
			it->second->SetSubIndexHidden(!visible);
		}
	}

	// Hide orphaned segments whose identity changed in the engine's segment data
	// (e.g. start index or numTris changed → key differs). They remain in the map
	// for reuse if the engine flips the key back.
	for (auto& [key, segMesh] : m_SegmentMap) {
		if (!m_VisitedKeys.contains(key))
			segMesh->SetSubIndexHidden(true);
	}
}

void SubIndexMesh::CommitDirtyFlags()
{
	// Propagates dirty flags to the segment clusters and clears them
	for (auto& segMesh : m_Segments) {
		segMesh->CommitDirtyFlags();
	}

	// Clear dirty flags after they've been "consumed" by the cluster
	ClearDirtyFlags();
}

void SubIndexMesh::CreateSegment(uint32_t start, uint32_t numTris)
{
	// m_BSTriShape is known to be a BSSubIndexTriShape here (Update verified via
	// AsSubIndexTriShape before calling CreateSegment). The cast is safe.
	auto* subIndexShape = static_cast<RE::BSSubIndexTriShape*>(m_BSTriShape);

	// Pass `this` as a raw back-pointer. Lifetime is safe: the SubIndexMesh owns the
	// SubIndexSegmentMesh via unique_ptr in m_Segments, so the segment is destroyed
	// before the manager.
	auto segMesh = eastl::make_unique<SubIndexSegmentMesh>(this, subIndexShape, start, numTris);
	if (!segMesh->IsReady())
		return;

	auto* rawSeg = segMesh.get();

	// Create a per-segment cluster in SceneGraph::m_SubIndexSegmentClusters and add
	// the segment to it. Each segment gets its own BLAS / InstanceData / TLAS entry.
	// The cluster lives in m_SubIndexSegmentClusters for the lifetime of the segment
	// (the segment is never destroyed unless the parent is destroyed), so the cluster's
	// hash-map address is stable → iteration order in Phase E1 is stable.
	auto sceneGraph = Scene::GetSingleton()->GetSceneGraph();
	auto* cluster = sceneGraph->GetOrCreateSegmentCluster(rawSeg, m_Owner);
	cluster->AddMember(rawSeg);

	// Copy world state from the manager (SyncSegments already cleared old segments
	// before the visibility loop; new segments get their world state here).
	rawSeg->SyncFrom(this);

	const uint64_t key = MakeSegmentKey(start, numTris);
	m_Segments.push_back(eastl::move(segMesh));
	m_SegmentMap[key] = rawSeg;
}

void SubIndexMesh::DestroyAllSegments()
{
	for (auto& segmentMesh: m_Segments)
	{
		segmentMesh->GetCluster()->RemoveMember(segmentMesh.get());
	}

	m_SegmentMap.clear();
	m_Segments.clear();
}

void SubIndexMesh::OnDestroy()
{
	// Inherited behavior: null m_BSTriShape so subsequent BaseMesh::Update is a no-op
	// and the manager is recognized as "destroyed" by SceneGraph::OnDestroy.
	BaseMesh::OnDestroy();

	// Destroy all K segments (removes each from its cluster and m_SubIndexSegmentClusters,
	// then deletes the SubIndexSegmentMesh). The SubIndexMesh itself is deferred-destroyed
	// by SceneGraph's pending-destroy flow after the GPU fence resolves.
	DestroyAllSegments();
}
