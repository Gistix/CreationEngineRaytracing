#pragma once

#include "Core/Mesh/BaseMesh.h"
#include "Constants.h"

#include "Instance.hlsli"
#include "Light.hlsli"

#include <atomic>
#include <cstring>
#include <mutex>

class SceneGraph;
class BLASResource;

struct Light;

// Aggregates the geometry of all meshes belonging to a single owner (RE::TESObjectREFR) into one
// BLAS / one TLAS instance, to avoid many small overlapping AABBs. Meshes are referenced (weak_ptr)
// and owned by the SceneGraph registry. Null-owner meshes get a degenerate single-member cluster.
//
// The owner pointer is used only as a grouping key (never dereferenced). Transforms are captured in
// the traversal (while alive): the per-member local-to-owner is baked into each mesh's geometry descs,
// and the instance (owner-world) transform is cached here via SetInstanceTransform.
class BLASCluster
{
protected:
	enum class BuildMode
	{
		Skip,
		Rebuild,
		Update
	};

	enum Flags
	{
		None = 0,
		Updatable = 1 << 0,
		Player = 1 << 1,
		TwoSided = 1 << 2,
		FrustumCulled = 1 << 3,
		Dynamic = 1 << 4,
		Water = 1 << 5,
		MergedInstance = 1 << 6,
		LODClipped = 1 << 7
	};

	RE::TESObjectREFR* m_Owner = nullptr; // null for orphan (no-owner) clusters; comparison key only

	eastl::vector<BaseMesh*> m_Members;
	eastl::hash_set<BaseMesh*> m_MemberSet;
	mutable std::mutex m_MemberMutex;

	std::vector<nvrhi::rt::GeometryDesc> m_GeometryDescs;

	eastl::vector<uint16_t> m_GeometrySlots;

	nvrhi::rt::AccelStructHandle m_BLAS;
	eastl::shared_ptr<BLASResource> m_BLASResource;

	eastl::string m_Name;

	float3x4 m_Transform = Constants::kIdentityTransform;
	float3x4 m_PrevTransform = Constants::kIdentityTransform;
	bool m_NeedsPrevInit = true;

	// Used to calculate instance light data
	RE::NiBound m_WorldBound;

	friend class SceneGraph;

	uint32_t m_UpdateCount = 0;
	uint64_t m_LastBuildFrame = Constants::INVALID_FRAME_INDEX;

	// TLAS instance slot, assigned during SceneGraph::Update population
	uint32_t m_InstanceIndex = 0; 

	CESEAdapter::REX::EnumSet<Flags> m_Flags = Flags::None;

	CESEAdapter::REX::EnumSet<DirtyFlags> m_DirtyFlags = DirtyFlags::None;
	mutable std::mutex m_DirtyMutex;

	// Last frame a member asked for an Update()
	std::atomic<uint64_t> m_UpdateRequestFrame = Constants::INVALID_FRAME_INDEX;

	// Last frame the walk reached a member, and so found the owner alive
	std::atomic<uint64_t> m_VisitedFrame = Constants::INVALID_FRAME_INDEX;

	// Last frame of Update(): a gap means there is no motion history
	uint64_t m_LastUpdateFrame = Constants::INVALID_FRAME_INDEX;

	// Index in SceneGraph::m_AllClusters and m_ClusterWork
	uint32_t m_WorkIndex = UINT32_MAX;

	// In this frame's SceneGraph::m_QueuedClusters, or on the way there
	std::atomic<bool> m_Queued = false;

	bool m_IsValid = false;

	// This frame's Update() changed what WriteInstanceData() or the geometry slots hold
	bool m_InstanceChanged = true;

	virtual bool UpdateTransform();
	// Brings the geometry up to date with the members. Returns the number of visible geometry entries.
	uint32_t UpdateGeometry();

	BuildMode DetermineBuildMode(SceneGraph* sceneGraph, uint64_t frameIndex);

	void PromoteToDynamic(SceneGraph* sceneGraph);

	nvrhi::rt::AccelStructDesc MakeDesc(BuildMode mode) const;

	void SetValid(bool valid) { m_IsValid = valid; }
public:
	explicit BLASCluster(RE::TESObjectREFR* owner);

	void AddMember(BaseMesh* mesh);
	void RemoveMember(BaseMesh* mesh);

	const auto& GetMembers() const { return m_Members; }

	const eastl::shared_ptr<BLASResource>& GetBLASResource() const noexcept { return m_BLASResource; }
	nvrhi::rt::IAccelStruct* GetBLAS() const;

	inline bool IsPlayer() const { return m_Flags.all(Flags::Player); }

	void UpdateDirtyFlags(const DirtyFlags& meshDirtyFlags);

	// No live members remain.
	bool Empty() const;

	// Has visible meshes — valid only after Update() has been called this frame.
	bool Valid() const;

	// Rebuilds or refits the BLAS as needed (once per frame), pulling dirty state from its members.
	void BuildUpdate(SceneGraph* sceneGraph);

	nvrhi::rt::InstanceDesc MakeInstanceDesc() const;

	virtual uint32_t GetInstanceCount() const { return Valid() ? 1u : 0u; }

	// Writes `count` (GetInstanceCount()) TLAS instances for buildTopLevelAccelStructFromBuffer: the BLAS is given
	// by device address, and outBLAS keeps each referenced BLAS alive while the TLAS is in flight. Called
	// concurrently for distinct clusters after BuildClusters; reads cluster-local state only.
	virtual void WriteInstanceDescs(nvrhi::rt::InstanceDesc* outDescs, nvrhi::rt::AccelStructHandle* outBLAS, uint32_t count) const;

	void SetInstanceIndex(uint32_t index) { m_InstanceIndex = index; }
	uint32_t GetInstanceIndex() const { return m_InstanceIndex; }

	// Updates the cluster and returns the number of visible geometry entries.
	//
	// Phase G worker contract: Update() may be invoked concurrently for DISTINCT clusters by the scene
	// graph's thread pool. Implementations (and everything they reach) must therefore touch only
	// cluster-local state and internally thread-safe managers (MeshManager, etc.); shared SceneGraph
	// registries and light data are read-only for the duration of the phase. Membership is immutable
	// while Update() runs. Do not add unsynchronized writes to shared SceneGraph state here.
	virtual uint32_t Update();

	// Instead of Update() in a frame the walk reached none of the members: they are off screen, and the owner may have
	// been deleted since. Only follows the members that left; the transform and bound stay as they were.
	uint32_t UpdateUnvisited();

	bool WasVisited(uint64_t frameIndex) const { return m_VisitedFrame.load(std::memory_order_relaxed) == frameIndex; }

	// Thread safe
	void MarkVisited(uint64_t frameIndex)
	{
		if (!WasVisited(frameIndex))
			m_VisitedFrame.store(frameIndex, std::memory_order_relaxed);
	}

	// Whether the caller is the one to add the cluster to the queue. Thread safe.
	bool TryQueue() { return !m_Queued.load(std::memory_order_relaxed) && !m_Queued.exchange(true, std::memory_order_relaxed); }

	bool IsDirty() const { return m_DirtyFlags.get() != DirtyFlags::None; }

	const auto& GetGeometrySlots() const { return m_GeometrySlots; }

	bool HasInstanceChanged() const { return m_InstanceChanged; }

	// Raster only: Update() can be left out when no member asked for it this frame. Every member that is updated asks
	// (RequestUpdate), and so does a skipped one when the cluster's bound is out of date (NotifySkippedMember). What is
	// left can't be drawn, and the bound the GPU culls it by is the current one.
	bool CanSkipUpdate(uint64_t frameIndex) const
	{
		return m_IsValid && m_UpdateRequestFrame.load(std::memory_order_relaxed) != frameIndex && m_DirtyFlags.get() == DirtyFlags::None;
	}

	// Both thread safe, called by the members' updates
	void RequestUpdate(uint64_t frameIndex)
	{
		if (m_UpdateRequestFrame.load(std::memory_order_relaxed) != frameIndex)
			m_UpdateRequestFrame.store(frameIndex, std::memory_order_relaxed);
	}

	// worldBound: the bound UpdateTransform would give the cluster now
	void NotifySkippedMember(const RE::NiBound& worldBound, uint64_t frameIndex)
	{
		if (std::memcmp(&m_WorldBound, &worldBound, sizeof(RE::NiBound)) != 0)
			RequestUpdate(frameIndex);
	}

	virtual void WriteInstanceData(uint32_t firstMesh, uint32_t meshCount, InstanceData* outInstances, float4* outBounds) const;
};
