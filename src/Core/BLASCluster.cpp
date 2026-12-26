#include "Core/BLASCluster.h"
#include "Core/BLASManager.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Renderer.h"
#include "Util.h"
#include "Types/RE/RE.h"
#include "Types/InstanceMask.h"

#include <eastl/algorithm.h>

BLASCluster::BLASCluster(RE::TESObjectREFR* owner) :
	m_Owner(owner)
{
	if (m_Owner)
		m_Name = { std::format("Cluster {:08X}", m_Owner->GetFormID()).c_str() };
	else
		m_Name = { "Cluster (orphan)" };

	m_Flags.set(owner && Util::IsPlayer(owner), Flags::Player);
}

void BLASCluster::AddMember(BaseMesh* mesh)
{
	{
		std::scoped_lock lock(m_MemberMutex);
		auto [it, inserted] = m_MemberSet.emplace(mesh);
		if (!inserted)
			return;

		m_Members.push_back(mesh);
	}

	mesh->SetCluster(this);

	{
		std::scoped_lock lock(m_DirtyMutex);		
		m_DirtyFlags.set(DirtyFlags::Mesh);
	}
}

void BLASCluster::RemoveMember(BaseMesh* mesh)
{
	auto* sceneGraph = Scene::GetSingleton()->GetSceneGraph();

	{
		std::scoped_lock lock(m_MemberMutex);
		const bool removed = m_MemberSet.erase(mesh);
		if (!removed)
			return;

		m_Members.erase_last(mesh);

		if (m_Members.empty())
			sceneGraph->MarkEmptyClusters();
	}

	mesh->SetCluster(nullptr);

	{
		std::scoped_lock lock(m_DirtyMutex);
		m_DirtyFlags.set(DirtyFlags::Mesh);
	}

	// The members that are left may not be visited this frame
	sceneGraph->QueueCluster(this);
}

bool BLASCluster::UpdateTransform() {

	if (m_Owner) {
		auto* object = m_Owner->Get3D(false);
		if (!object)
			return false;
		float3x4 transform;
		XMStoreFloat3x4(&transform, Util::Math::GetXMFromNiTransform(object->world));

		// The first person node is placed at origin and only properly translated during first person view rendering.
		// Uses the same transform as the meshes, so their local transforms are composed from small, matching values.
		if (IsPlayer()) {
			const auto sceneGraph = Scene::GetSingleton()->GetSceneGraph();
			if (sceneGraph->GetDrawFirstPerson()) {
				object = Util::Adapter::GetFirstPerson3D(RE::PlayerCharacter::GetSingleton());
				if (!object)
					return false;
				transform = sceneGraph->GetFirstPersonTransform(object->world);
			}
		}

		if (m_NeedsPrevInit) {
			m_PrevTransform = transform;
			m_NeedsPrevInit = false;
		} else {
			m_PrevTransform = m_Transform;
		}

		m_Transform = transform;

		m_WorldBound = object->worldBound;
	}
	else {
		if (m_Members.empty()) {
			m_Transform = Constants::kIdentityTransform;
			m_PrevTransform = Constants::kIdentityTransform;
			m_NeedsPrevInit = false;
		}
		else {
			const auto& mesh = m_Members.front();
			m_Transform = mesh->GetTransform();

			if (m_NeedsPrevInit) {
				m_PrevTransform = m_Transform;
				m_NeedsPrevInit = false;
			} else {
				m_PrevTransform = mesh->GetPrevTransform();
			}

			m_WorldBound = mesh->GetWorldBound();
		}
	}

	return true;
}

bool BLASCluster::Empty() const
{
	return m_Members.empty();
}

bool BLASCluster::Valid() const
{
	return m_IsValid;
}

nvrhi::rt::IAccelStruct* BLASCluster::GetBLAS() const
{
	if (m_BLASResource && m_BLASResource->m_BLAS)
		return m_BLASResource->m_BLAS.Get();
	return m_BLAS.Get();
}

void BLASCluster::UpdateDirtyFlags(const DirtyFlags& meshDirtyFlags)
{
	if (meshDirtyFlags == DirtyFlags::None)
		return;

	std::scoped_lock lock(m_DirtyMutex);
	m_DirtyFlags.set(meshDirtyFlags);
}

uint32_t BLASCluster::Update()
{
	// Left out in between: the first update starts without motion history
	const uint64_t frameIndex = Renderer::GetSingleton()->GetFrameIndex();
	if (m_LastUpdateFrame + 1 != frameIndex)
		m_NeedsPrevInit = true;
	m_LastUpdateFrame = frameIndex;

	const float3x4 lastTransform = m_Transform;
	const float3x4 lastPrevTransform = m_PrevTransform;
	const RE::NiBound lastWorldBound = m_WorldBound;

	if (!UpdateTransform()) {
		m_IsValid = false;
		m_InstanceChanged = true;
		return 0;
	}

	m_InstanceChanged =
		std::memcmp(&lastTransform, &m_Transform, sizeof(float3x4)) != 0 ||
		std::memcmp(&lastPrevTransform, &m_PrevTransform, sizeof(float3x4)) != 0 ||
		std::memcmp(&lastWorldBound, &m_WorldBound, sizeof(RE::NiBound)) != 0;

	return UpdateGeometry();
}

uint32_t BLASCluster::UpdateUnvisited()
{
	m_InstanceChanged = false;

	// Nothing a member could do off screen makes it valid again
	if (!m_IsValid)
		return 0;

	return UpdateGeometry();
}

uint32_t BLASCluster::UpdateGeometry()
{
	auto sceneGraph = Scene::GetSingleton()->GetSceneGraph();
	const bool buildsAccelStructs = sceneGraph->BuildsAccelStructs();

	// LOD in the clip volume goes through the hit test, which discards what raster's clip distance removes
	{
		bool lodClipped = false;

		const auto& clipVolume = sceneGraph->GetLODClipVolume();
		if (buildsAccelStructs && clipVolume.active) {
			for (const auto& mesh : m_Members) {
				if (!mesh->IsHidden() && mesh->TouchesLODClipVolume(clipVolume)) {
					lodClipped = true;
					break;
				}
			}
		}

		m_Flags.set(lodClipped, Flags::LODClipped);
	}

	// Only those who affect geometry count or its flags
	if (m_DirtyFlags.any(DirtyFlags::Visibility, DirtyFlags::Mesh, DirtyFlags::Alpha)) {
		m_Flags.reset(Flags::Updatable, Flags::TwoSided, Flags::Dynamic, Flags::Water, Flags::MergedInstance);

		m_GeometryDescs.clear();
		m_GeometrySlots.clear();
		m_InstanceChanged = true;

		auto* meshManager = sceneGraph->GetMeshManager().get();

		for (const auto& mesh : m_Members) {
			if (mesh->IsHidden())
				continue;

			const auto& entries = mesh->GetGeometryEntries();
			if (entries.empty())
				continue;

			if (mesh->IsUpdatable())
				m_Flags.set(Flags::Updatable);

			if (mesh->IsMergedInstance())
				m_Flags.set(Flags::MergedInstance);

			if (mesh->IsTwoSided())
				m_Flags.set(Flags::TwoSided);

			if (mesh->GetMaterial() && mesh->GetMaterial()->GetData()->Type == MaterialBase::Type::Water)
				m_Flags.set(Flags::Water);

			const uint16_t vertexID = mesh->GetVertexID();
			const auto vertexDesc = VertexDesc(mesh->GetVertexDescRaw());
			const auto meshType = static_cast<uint16_t>(mesh->GetType());
			const auto dynamicIndex = static_cast<uint16_t>(mesh->GetDynamicIndex());
			const auto meshIndex = mesh->GetMeshIndex();
			const auto materialIndex = static_cast<uint32_t>(mesh->GetMaterial()->GetOffset());

			if (mesh->IsMergedInstance()) {
				// N geometry descs share a single mesh slot (one remap entry / TLAS span per group);
				// the per-instance transform is resolved at hit time from the instance transform pool.
				const auto& entry = entries[0];
				for (const auto& geometryEntry : entries)
					m_GeometryDescs.push_back(geometryEntry.desc);
				m_GeometrySlots.push_back(entry.geometryIndex);

				// Shading reads the native per-instance blade geometry; the BLAS geometry spans every instance.
				const auto shading = mesh->GetShadingGeometry();
				MeshData md(
					mesh->GetIndexID(0),
					vertexID,
					vertexDesc,
					shading.vertexCount,
					shading.triangleCount,
					meshType,
					dynamicIndex,
					meshIndex,
					mesh->GetMeshDataFlags(),
					shading.indexOffset,
					shading.vertexOffset,
					materialIndex,
					mesh->GetInstanceTransformBase(),
					mesh->GetInstanceCount());

				meshManager->WriteMeshData(entry.geometryIndex, md);
				meshManager->WriteMeshBound(entry.geometryIndex, float4(0.0f, 0.0f, 0.0f, 0.0f));
			}
			else {
				for (size_t i = 0; i < entries.size(); i++) {
					const auto& entry = entries[i];
					m_GeometryDescs.push_back(entry.desc);
					m_GeometrySlots.push_back(entry.geometryIndex);

					auto& geomTris = entry.desc.geometryData.triangles;
					MeshData md(
						mesh->GetIndexID(i),
						vertexID,
						vertexDesc,
						geomTris.vertexCount,
						geomTris.indexCount / 3,
						meshType,
						dynamicIndex,
						meshIndex,
						mesh->GetMeshDataFlags(),
						static_cast<uint32_t>(geomTris.indexOffset),
						static_cast<uint32_t>(geomTris.vertexOffset),
						materialIndex
					);

					meshManager->WriteMeshData(entry.geometryIndex, md);
					meshManager->WriteMeshBound(entry.geometryIndex, mesh->GetModelBound());
				}
			}
		}

		auto* blasManager = sceneGraph->GetBLASManager().get();
		if (!buildsAccelStructs) {
			// Raster only reads the mesh data written above. The BLAS (if any) goes stale until SceneGraph marks the
			// cluster dirty again for a traced mode.
		}
		else if (m_GeometryDescs.empty()) {
			m_BLASResource = nullptr;
			m_BLAS = nullptr;
		}
		else if (m_Flags.all(Flags::Updatable) || m_Flags.all(Flags::MergedInstance)) {
			std::vector<nvrhi::BufferHandle> bufferRefs;
			const size_t refCount = m_Flags.all(Flags::MergedInstance) ? 1 : m_GeometryDescs.size();
			bufferRefs.reserve(refCount * 4);
			for (size_t i = 0; i < refCount; ++i) {
				const auto& d = m_GeometryDescs[i];
				if (d.geometryType == nvrhi::rt::GeometryType::Triangles) {
					if (d.geometryData.triangles.vertexBuffer)
						bufferRefs.push_back(d.geometryData.triangles.vertexBuffer);

					if (d.geometryData.triangles.indexBuffer)
						bufferRefs.push_back(d.geometryData.triangles.indexBuffer);

					if (d.geometryData.triangles.ommIndexBuffer)
						bufferRefs.push_back(d.geometryData.triangles.ommIndexBuffer);

					if (d.transformBuffer)
						bufferRefs.push_back(d.transformBuffer);
				}
			}
			auto buildFlags = MakeDesc(BuildMode::Rebuild).buildFlags;
			m_BLASResource = blasManager->CreateDedicatedBLAS(m_GeometryDescs, buildFlags, bufferRefs, m_Name);
			m_BLAS = m_BLASResource->m_BLAS;
		}
		else {
			BLASKey key;
			key.baseFormID = (m_Owner && m_Owner->GetObjectReference()) ? m_Owner->GetObjectReference()->GetFormID() : 0;
			key.buildFlags = static_cast<uint32_t>(MakeDesc(BuildMode::Rebuild).buildFlags);

			std::vector<nvrhi::BufferHandle> bufferRefs;
			std::vector<nvrhi::rt::GeometryDesc> sharedDescs;
			sharedDescs.reserve(m_GeometryDescs.size());

			RE::NiTransform rootWorldInv;
			bool hasRootWorldInv = false;
			if (m_Owner) {
				auto* object = m_Owner->Get3D(false);
				if (object) {
					rootWorldInv = object->world.Invert();
					hasRootWorldInv = true;
				}
			}

			for (const auto& mesh : m_Members) {
				if (mesh->IsHidden())
					continue;

				float3x4 relTransform = Constants::kIdentityTransform;
				bool hasRelTransform = false;

				if (hasRootWorldInv) {
					relTransform = Util::Math::ComputeLocalToRoot(rootWorldInv, mesh->GetWorld());
					hasRelTransform = !Util::Math::MatrixNearEqual(relTransform, Constants::kIdentityTransform);
				}

				const auto& entries = mesh->GetGeometryEntries();
				for (const auto& entry : entries) {
					auto geomDesc = entry.desc;
					const auto& geomTris = geomDesc.geometryData.triangles;

					if (geomTris.vertexBuffer)
						bufferRefs.push_back(geomTris.vertexBuffer);
					if (geomTris.indexBuffer)
						bufferRefs.push_back(geomTris.indexBuffer);
					if (geomTris.ommIndexBuffer)
						bufferRefs.push_back(geomTris.ommIndexBuffer);

					// The shared transform buffer slot is assigned by BLASManager, and only when this
					// key misses the cache; the relative transform itself travels in the key.
					geomDesc.transformBuffer = nullptr;
					geomDesc.transformBufferOffset = 0;
					geomDesc.useTransform = hasRelTransform;

					sharedDescs.push_back(geomDesc);

					BLASGeometryKey geomKey;
					geomKey.nativeIndexBuffer = GetNativeBufferPointer(geomTris.indexBuffer);
					geomKey.indexOffset = geomTris.indexOffset;
					geomKey.indexCount = geomTris.indexCount;
					geomKey.nativeVertexBuffer = GetNativeBufferPointer(geomTris.vertexBuffer);
					geomKey.vertexOffset = geomTris.vertexOffset;
					geomKey.vertexCount = geomTris.vertexCount;
					geomKey.vertexStride = geomTris.vertexStride;
					geomKey.geometryFlags = static_cast<uint32_t>(geomDesc.flags);
					geomKey.hasRelativeTransform = hasRelTransform;
					geomKey.relativeTransform = hasRelTransform ? relTransform : Constants::kIdentityTransform;
					geomKey.ommHash = mesh->GetOmmHash();

					key.geometries.push_back(geomKey);
				}
			}

			key.ComputeHash();

			auto buildFlags = MakeDesc(BuildMode::Rebuild).buildFlags;
			m_BLASResource = blasManager->GetOrCreateSharedBLAS(key, sharedDescs, buildFlags, bufferRefs, m_Name);
			m_BLAS = m_BLASResource->m_BLAS;
			m_GeometryDescs = m_BLASResource->m_GeometryDescs;
		}
	}
	else if (buildsAccelStructs && m_DirtyFlags.any(DirtyFlags::Transform) && m_BLASResource && m_BLASResource->m_IsShared) {
		PromoteToDynamic(sceneGraph);
	}

	// BuildUpdate clears the flags in traced modes; raster only never calls it, so consume them here or every cluster
	// redoes the full rebuild above each frame
	if (!buildsAccelStructs) {
		std::scoped_lock lock(m_DirtyMutex);
		m_DirtyFlags.reset();
	}

	const uint32_t meshCount = static_cast<uint32_t>(m_GeometrySlots.size());

	m_IsValid = meshCount > 0;
	if (m_IsValid) {
		auto* camera = sceneGraph->GetCamera();

		const bool bypassFrustumCulling = m_Flags.all(Flags::Player) && sceneGraph->GetDrawFirstPerson();

		const bool inFrustum = bypassFrustumCulling || camera->PointInFrustum(m_WorldBound.center, Util::Adapter::GetNiBoundRadius(m_WorldBound));
		m_Flags.set(!inFrustum, Flags::FrustumCulled);
	}

	return meshCount;
}

void BLASCluster::WriteInstanceDescs(nvrhi::rt::InstanceDesc* outDescs, nvrhi::rt::AccelStructHandle* outBLAS, uint32_t count) const
{
	if (count == 0)
		return;

	auto* blas = GetBLAS();

	outDescs[0] = MakeInstanceDesc();
	outDescs[0].blasDeviceAddress = blas ? blas->getDeviceAddress() : 0;
	outBLAS[0] = blas;
}

void BLASCluster::WriteInstanceData(uint32_t firstMesh, uint32_t meshCount, InstanceData* outInstances, float4* outBounds) const
{
	InstanceData& instanceData = outInstances[0];
	instanceData.Transform = m_Transform;
	instanceData.PrevTransform = m_PrevTransform;
	instanceData.LightData = {};
	instanceData.FirstGeometryID = firstMesh;
	instanceData.NumGeometry = meshCount;
	instanceData.Alpha = 1.0f;

	const float3 center = Util::Math::Float3(m_WorldBound.center);
	outBounds[0] = float4(center.x, center.y, center.z, Util::Adapter::GetNiBoundRadius(m_WorldBound));
}

nvrhi::rt::AccelStructDesc BLASCluster::MakeDesc(BuildMode mode) const
{
	auto blasDesc = nvrhi::rt::AccelStructDesc()
		.setIsTopLevel(false)
		.setDebugName(m_Name.c_str());

	// Updatable/dynamic clusters favour fast builds (frequent refits) unless forced to fast trace;
	// static clusters always favour fast traversal. Refits must reuse the original build flags, which holds
	// since both are derived from the cluster flags here.
	if (m_Flags.any(Flags::Updatable, Flags::Dynamic)) {
		blasDesc.buildFlags = Constants::BLAS_FORCE_FAST_TRACE
			? nvrhi::rt::AccelStructBuildFlags::PreferFastTrace
			: nvrhi::rt::AccelStructBuildFlags::PreferFastBuild;
		blasDesc.buildFlags |= (mode == BuildMode::Update
			? nvrhi::rt::AccelStructBuildFlags::PerformUpdate
			: nvrhi::rt::AccelStructBuildFlags::AllowUpdate);
	} else {
		blasDesc.buildFlags = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
	}

	return blasDesc;
}

void BLASCluster::PromoteToDynamic(SceneGraph* sceneGraph)
{
	m_Flags.set(Flags::Updatable, Flags::Dynamic);

	m_GeometryDescs.clear();
	std::vector<nvrhi::BufferHandle> bufferRefs;

	for (const auto& mesh : m_Members) {
		if (mesh->IsHidden())
			continue;

		for (const auto& entry : mesh->GetGeometryEntries()) {
			m_GeometryDescs.push_back(entry.desc);

			if (entry.desc.transformBuffer)
				bufferRefs.push_back(entry.desc.transformBuffer);

			if (entry.desc.geometryType == nvrhi::rt::GeometryType::Triangles) {
				const auto& tris = entry.desc.geometryData.triangles;
				if (tris.vertexBuffer)
					bufferRefs.push_back(tris.vertexBuffer);
				if (tris.indexBuffer)
					bufferRefs.push_back(tris.indexBuffer);
				if (tris.ommIndexBuffer)
					bufferRefs.push_back(tris.ommIndexBuffer);
			}
		}
	}

	auto* blasManager = sceneGraph->GetBLASManager().get();
	auto buildFlags = MakeDesc(BuildMode::Rebuild).buildFlags;

	m_BLASResource = blasManager->CreateDedicatedBLAS(m_GeometryDescs, buildFlags, bufferRefs, m_Name);
	m_BLAS = m_BLASResource->m_BLAS;
	m_UpdateCount = 0;
}

BLASCluster::BuildMode BLASCluster::DetermineBuildMode(SceneGraph* sceneGraph, uint64_t frameIndex)
{
	const bool firstBuild = (m_LastBuildFrame == Constants::INVALID_FRAME_INDEX);
	const bool hasMesh = m_DirtyFlags.any(DirtyFlags::Mesh);
	const bool hasVisibility = m_DirtyFlags.any(DirtyFlags::Visibility);
	const bool hasAlpha = m_DirtyFlags.any(DirtyFlags::Alpha);
	const bool hasUpdate = m_DirtyFlags.any(DirtyFlags::Vertex, DirtyFlags::Skin, DirtyFlags::Transform);
	const bool isOrphan = (m_Owner == nullptr);

	const bool isSharedAndBuilt = m_BLASResource && m_BLASResource->m_IsShared && m_BLASResource->IsValid() && !m_BLASResource->m_IsDirty;

	if (!isSharedAndBuilt) {
		if (firstBuild || !GetBLAS() || hasMesh || hasAlpha || (!isOrphan && hasVisibility))
			return BuildMode::Rebuild;
	} else if (!GetBLAS() || hasAlpha) {
		return BuildMode::Rebuild;
	}

	if (hasUpdate) {
		if (m_Flags.any(Flags::Updatable, Flags::Dynamic)) {
			if (m_UpdateCount >= Constants::MAX_BLAS_UPDATES_BEFORE_MAINTENANCE &&
				sceneGraph->TryMaintenanceRebuild(frameIndex))
				return BuildMode::Rebuild;

			return BuildMode::Update;
		}

		return BuildMode::Skip;
	}

	return BuildMode::Skip;
}

nvrhi::rt::InstanceDesc BLASCluster::MakeInstanceDesc() const
{
	uint8_t instanceMask = m_Flags.all(Flags::Water) ? InstanceMask::Water : InstanceMask::Default;
	if (m_Flags.all(Flags::FrustumCulled))
		instanceMask |= InstanceMask::FrustumCulled;

	auto instanceFlags = m_Flags.all(Flags::TwoSided) ? nvrhi::rt::InstanceFlags::TriangleCullDisable : nvrhi::rt::InstanceFlags::None;

	// Every hit on clipped LOD must reach the hit test, opacity micromaps included
	if (m_Flags.all(Flags::LODClipped))
		instanceFlags = instanceFlags | nvrhi::rt::InstanceFlags::ForceNonOpaque | nvrhi::rt::InstanceFlags::DisableOMMs;

	auto instanceDesc = nvrhi::rt::InstanceDesc()
		.setInstanceID(m_InstanceIndex)
		.setInstanceMask(instanceMask)
		.setTransform(m_Transform.f)
		.setFlags(instanceFlags)
		.setBLAS(GetBLAS());

	return instanceDesc;
}

void BLASCluster::BuildUpdate(SceneGraph* sceneGraph)
{
	auto* renderer = Renderer::GetSingleton();
	const auto frameIndex = renderer->GetFrameIndex();

	if (frameIndex == m_LastBuildFrame) {
		return;
	}

	const auto buildMode = DetermineBuildMode(sceneGraph, frameIndex);
	if (buildMode == BuildMode::Skip) {
		if (m_BLASResource && m_BLASResource->IsValid()) {
			m_BLAS = m_BLASResource->m_BLAS;
		}
		m_DirtyFlags.reset();
		m_LastBuildFrame = frameIndex;
		return;
	}

	if (buildMode == BuildMode::Rebuild)
		m_UpdateCount = 0;
	else
		m_UpdateCount++;

	if (m_GeometryDescs.empty() || !m_BLASResource) {
		m_BLAS = nullptr;
		m_LastBuildFrame = frameIndex;
		m_DirtyFlags.reset();
		return;
	}

	auto* blasManager = sceneGraph->GetBLASManager().get();
	blasManager->BuildResource(m_BLASResource, buildMode == BuildMode::Rebuild);
	m_BLAS = m_BLASResource->m_BLAS;

	m_DirtyFlags.reset();
	m_LastBuildFrame = frameIndex;
}
