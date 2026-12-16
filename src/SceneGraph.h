#pragma once

#include "Core/Mesh/BaseMesh.h"
#include "Core/BLASCluster.h"
#include "Core/ParallelTriShapeWalker.h"
#include "Core/ThreadPool.h"

#include "Core/MeshManager.h"
#include "Core/BLASManager.h"
#include "Core/OmmManager.h"
#include "core/Light.h"
#include "core/MaterialManager.h"
#include "Core/TextureManager.h"
#include "Core/IndexPools.h"

#include "Light.hlsli"
#include "Mesh.hlsli"
#include "Instance.hlsli"
#include "Transform.hlsli"
#include "Interop/LandLODUpdate.hlsli"

#include "Constants.h"
#include "Types/BindlessTableManager.h"
#include "Types/BindlessTable.h"
#include "Types/VectorStorage.h"
#include "Types/RE/RE.h"
#include "Types/RingBuffer.h"
#include "Utils/Adapter.h"

#include <eastl/array.h>
#include <eastl/vector_set.h>
#include <eastl/unordered_set.h>
#include <ankerl/unordered_dense.h>

#include "Types/PassTiming.h"
#include "Types/InstancedData.h"

#include <shared_mutex>

class LandLODMesh;
class SubIndexSegmentMesh;

class SceneGraph
{
	friend class ParallelTriShapeWalker;

	RE::NiCamera* m_Camera = nullptr;
	bool m_DrawFirstPerson = false;

	// False when no pass traces this frame (raster only): clusters keep their mesh data current but skip BLAS work
	bool m_BuildsAccelStructs = true;
	std::atomic<bool> m_HasEmptyClusters{ false };

	// Captured once per update so meshes, clusters and the shader constants agree on it
	Util::Adapter::LODClipVolume m_LODClipVolume;
	// First person geometry is placed at eye + A * (p - firstPersonCamera), see UpdateCamera
	DirectX::XMFLOAT3X3 m_FirstPersonFOVCorrection{ 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
	RE::NiPoint3 m_FirstPersonEye = Util::Adapter::GetNiPoint3Zero();
	RE::NiPoint3 m_FirstPersonCamera = Util::Adapter::GetNiPoint3Zero();

	ankerl::unordered_dense::map<RE::BSTriShape*, eastl::unique_ptr<BaseMesh>> m_Meshes;
	eastl::vector<BaseMesh*> m_CurrentVisible;
	eastl::vector<BaseMesh*> m_PreviousVisible;

	// Raster only: meshes no raster view can see. The walk skips most of them in any given frame, so they stay
	// registered without being visited. Each is hidden when it should have been: its bound is in view again, or it
	// missed its revisit. Holds all that takes, so that the check of every entry doesn't read the meshes.
	struct OffScreenMesh
	{
		RE::NiBound bound;
		uint32_t expireFrame; // m_WalkFrame
		BaseMesh* mesh;       // Null once it left the list
	};
	eastl::vector<OffScreenMesh> m_OffScreenMeshes;
	eastl::vector<uint32_t> m_OffScreenRemovals;
	uint32_t m_WalkFrame = 0;

	// One BLAS instance per owner reference
	ankerl::unordered_dense::map<RE::TESObjectREFR*, eastl::unique_ptr<BLASCluster>> m_OwnerClusters;

	// Meshes without an owner get a degenerate per-mesh cluster
	ankerl::unordered_dense::map<RE::BSTriShape*, eastl::unique_ptr<BLASCluster>> m_OrphanClusters;

	// One BLAS instance per SubIndexMesh segment
	// Each SubIndexSegmentMesh lives in its own cluster so it gets its own BLAS
	ankerl::unordered_dense::map<SubIndexSegmentMesh*, eastl::unique_ptr<BLASCluster>> m_SubIndexSegmentClusters;

	// Every cluster of the maps above and of m_GrassGroupClusters, in no particular order. Kept between frames:
	// clusters join and leave in Phase F (RegisterClusters, UnregisterCluster).
	eastl::vector<BLASCluster*> m_AllClusters;

	// Clusters Phase G has to look at this frame, each once (BLASCluster::TryQueue): the ones with a visited member and
	// the ones that lost a member. With acceleration structures to build it goes through all of them instead.
	eastl::vector<BLASCluster*> m_QueuedClusters;

	// Filled from worker threads, under the mutex. Removed segment clusters stay alive until Phase F takes them off
	// the lists.
	std::mutex m_ClusterListMutex;
	eastl::vector<BLASCluster*> m_NewClusters;
	eastl::vector<eastl::unique_ptr<BLASCluster>> m_RemovedClusters;

	void AddNewCluster(BLASCluster* cluster);
	void RegisterClusters();
	void UnregisterCluster(BLASCluster* cluster);

	// Phase G, parallel to m_AllClusters: one entry per cluster with its counts and
	// assigned mesh/instance base offsets. firstMesh/firstInstance = UINT32_MAX mark an invalid
	// (skipped/overflowed) cluster. Kept between frames: an entry that stays the same, for a cluster that
	// didn't change, leaves the CPU remap and instance data it wrote last frame in place.
	struct ClusterWork
	{
		uint32_t meshCount = 0;
		uint32_t instanceCount = 0;
		uint32_t firstMesh = UINT32_MAX;
		uint32_t firstInstance = UINT32_MAX;
		bool changed = true;
	};
	eastl::vector<ClusterWork> m_ClusterWork;
	// Entries of m_ClusterWork to write this frame
	eastl::vector<uint32_t> m_ClusterWrites;
	// The offsets have to be assigned again: a cluster left, or the counts of one changed
	bool m_ClusterLayoutChanged = true;

	eastl::vector<RE::BSTriShape*> m_DestroyedMeshes;
	eastl::vector<RE::BSTriShape*> m_DestroyedMeshesSwap;
	mutable std::mutex m_MeshDestroyMutex;

	// Guards m_Meshes inserts/erases against lookups from the write hooks
	std::shared_mutex m_MeshMapMutex;

	// Material manager
	eastl::shared_ptr<MaterialManager> m_MaterialManager;

	// LOD
	eastl::unordered_map<LandLODMesh*, LandLODUpdate> m_LandLODMeshUpdates;

	eastl::unordered_set<RE::BSLight*> m_TempActiveLights;
	eastl::map<RE::BSLight*, Light> m_Lights;

	eastl::array<LightData, Constants::LIGHTS_MAX> m_LightData;
	RingBuffer m_LightBuffer;

	// Light index remap between frames: x = previous to current, y = current to previous
	eastl::array<uint2, Constants::LIGHTS_MAX> m_LightRemapData;
	RingBuffer m_LightRemapBuffer;
	uint64_t m_LightUpdate = 0;

	// Mesh slot → InstanceID remap (ByteAddressBuffer, one packed uint32_t per entry: (instanceID << 16) | geometrySlot)
	eastl::array<uint32_t, Constants::NUM_MESHES_MAX> m_MeshSlotRemapData;
	RingBuffer m_MeshSlotRemapBuffer;

	// Instance
	eastl::array<InstanceData, Constants::NUM_INSTANCES_MAX> m_InstanceData;
	RingBuffer m_InstanceBuffer;

	// Per-instance world bounds (center.xyz, radius), consumed by the GPU light culling pass.
	eastl::array<float4, Constants::NUM_INSTANCES_MAX> m_InstanceBounds;
	RingBuffer m_InstanceBoundBuffer;

	// Compacted per-instance light index list + global atomic write cursor, produced on the GPU.
	RingBuffer m_InstanceLightList;
	RingBuffer m_InstanceLightCounter;

	eastl::unique_ptr<TextureManager> m_TextureManager;

	eastl::unique_ptr<BindlessTableManager> m_TriangleDescriptors;
	eastl::unique_ptr<IndexPools> m_IndexPools;
	eastl::unique_ptr<BindlessTableManager> m_VertexDescriptors;

	eastl::unique_ptr<BindlessTableManager> m_DynamicVertexReadDescriptors;
	eastl::unique_ptr<BindlessTable> m_SkinningDescriptors;
	eastl::unique_ptr<BindlessTable> m_VertexCopyDescriptors;
	eastl::unique_ptr<BindlessTable> m_VertexWriteDescriptors;
	eastl::unique_ptr<BindlessTable> m_DynamicVertexDescriptors;
	eastl::unique_ptr<BindlessTable> m_DynamicVertexLiveDescriptors;
	eastl::unique_ptr<BindlessTable> m_PrevPositionDescriptors;
	eastl::unique_ptr<BindlessTable> m_PrevPositionWriteDescriptors;
	eastl::unique_ptr<BindlessTable> m_AnimatedPositionDescriptors;
	eastl::unique_ptr<BindlessTable> m_AnimatedPositionWriteDescriptors;

	uint32_t m_NumMeshes = 0;
	uint32_t m_NumInstances = 0;

	uint64_t m_LastMaintenanceFrame = Constants::INVALID_FRAME_INDEX;
	uint32_t m_MaintenanceRebuildsThisFrame = 0;

	// Mesh/transform/properties buffer managed by MeshManager
	eastl::unique_ptr<MeshManager> m_MeshManager;
	eastl::unique_ptr<BLASManager> m_BLASManager;
	eastl::unique_ptr<OmmManager> m_OmmManager;

	std::shared_mutex m_OwnerClusterMutex;
	std::shared_mutex m_OrphanClusterMutex;
	std::shared_mutex m_SegmentClusterMutex;

	eastl::unique_ptr<ThreadPool> m_ThreadPool;
	eastl::vector<eastl::pair<BaseMesh*, RE::TESObjectREFR*>> m_UpdateList;
	eastl::vector<eastl::pair<RE::BSTriShape*, RE::TESObjectREFR*>> m_CreateList;

	// Per-worker output buffers used by the parallel Phase A traversal. Each worker accumulates into its
	// own slot; SceneGraph::Update concatenates them serially after WaitAll().
	//
	// Every push_back writes the vector's end pointer, so the slots are padded: with the vector headers
	// packed in one array, neighbouring workers wrote the same cache line on every leaf. The leading pad
	// keeps a slot's vectors at least a line away from its neighbours' whatever the array's alignment.
	struct WorkerSlot
	{
		char padFront[64];
		eastl::vector<eastl::pair<BaseMesh*, RE::TESObjectREFR*>> updateList;
		eastl::vector<eastl::pair<RE::BSTriShape*, RE::TESObjectREFR*>> createList;
		eastl::vector<BaseMesh*> currentVisible;
		eastl::vector<ParallelTriShapeWalker::Block> blocks;
		eastl::vector<BaseMesh*> offScreen;        // Skipped meshes that aren't in m_OffScreenMeshes yet
		eastl::vector<uint32_t> offScreenRemovals; // Indices into m_OffScreenMeshes
		eastl::vector<BLASCluster*> queuedClusters;
		eastl::vector<uint32_t> clusterWrites;
		bool clusterLayoutChanged = false;
		uint32_t skippedUpdates = 0;
		uint32_t skippedBranches = 0;
	};
	std::vector<WorkerSlot> m_WorkerSlots;  // std::vector: our EASTL allocator ignores alignment
	eastl::vector<ParallelTriShapeWalker::Branch> m_TraversalBranches;
	eastl::vector<ParallelTriShapeWalker::Block> m_TraversalBlocks;

	struct MeshCreateCandidate {
		RE::BSTriShape* bsTriShape;
		RE::TESObjectREFR* refr;
	};
	eastl::vector<MeshCreateCandidate> m_CreateCandidates;
	eastl::vector<eastl::vector<MeshCreateCandidate>> m_PerWorkerCreateCandidates;

	// Mesh helpers: route meshes into per-owner BLAS clusters (owner pointer used as key only).

	BLASCluster* GetOrCreateCluster(RE::TESObjectREFR* owner, RE::BSTriShape* bsTriShape);
	template <typename Key, typename Map>
	BLASCluster* GetOrCreateClusterImpl(Map& a_map, std::shared_mutex& a_mutex, Key a_key, RE::TESObjectREFR* a_owner);

	struct PerThreadResult
	{
		eastl::vector<eastl::pair<LightData, RE::BSLight*>> lights;
		eastl::vector<LightData> orphanLights;
		eastl::vector<eastl::pair<MeshData, RE::BSTriShape*>> meshes;
		eastl::vector<eastl::pair<InstanceData, RE::TESObjectREFR*>> instances;
	};

	eastl::unordered_map<RE::BSTriShape*, eastl::unique_ptr<InstancedData>> m_InstancedData;

	// Captured grass groups, keyed by the shared BSMultiStreamInstanceTriShape. Records are read
	// from InstanceGroup::vertexBuffer->m_data when BSMultiStreamInstanceTriShape::AttachQueuedGroups
	// (or AddGroup) attaches the group.
	struct GrassGroup
	{
		eastl::vector<uint8_t>                            records;
		uint32_t                                          count = 0;
		uint16_t                                          recordSize = 0;
#if defined(SKYRIM)
		RE::BSMultiStreamInstanceTriShape::InstanceGroup* instanceGroup = nullptr;
#endif
		uint64_t                                          serial = 0;  // globally unique key for the baked mesh
	};

	struct GrassShapeState
	{
		eastl::unordered_map<uint64_t, GrassGroup> groups;
		uint64_t nextGroupKey = 0;
		uint64_t version = 0;
	};

	eastl::unordered_map<RE::BSTriShape*, GrassShapeState> m_GrassShapes;
	mutable std::mutex m_GrassMutex;

	// One baked mesh + orphan BLAS cluster per captured group. Render-thread only.
	eastl::unordered_map<uint64_t, eastl::unique_ptr<BaseMesh>> m_GrassGroupMeshes;
	eastl::unordered_map<uint64_t, eastl::unique_ptr<BLASCluster>> m_GrassGroupClusters;
	uint64_t m_NextGrassGroupSerial = 1;

	BLASCluster* GetOrCreateGrassCluster(uint64_t a_serial);

public:
	void Initialize();

	inline auto& GetTriangleDescriptors() const { return m_TriangleDescriptors; }
	IndexPools* GetIndexPools() const { return m_IndexPools.get(); }
	inline auto& GetVertexDescriptors() const { return m_VertexDescriptors; }
	inline auto& GetTextureDescriptors() const { return m_TextureManager->m_TextureDescriptors; }
	inline auto& GetCubemapDescriptors() const { return m_TextureManager->m_CubemapDescriptors; }
	inline auto& GetDynamicVertexReadDescriptors() const { return m_DynamicVertexReadDescriptors; }
	inline auto& GetSkinningDescriptors() const { return m_SkinningDescriptors; }
	inline auto& GetVertexCopyDescriptors() const { return m_VertexCopyDescriptors; }
	inline auto& GetVertexWriteDescriptors() const { return m_VertexWriteDescriptors; }
	inline auto& GetDynamicVertexWriteDescriptors() const { return m_DynamicVertexDescriptors; }
	inline auto& GetDynamicVertexDescriptors() const { return m_DynamicVertexLiveDescriptors; }
	inline auto& GetPrevPositionDescriptors() const { return m_PrevPositionDescriptors; }
	inline auto& GetPrevPositionWriteDescriptors() const { return m_PrevPositionWriteDescriptors; }
	inline auto& GetAnimatedPositionDescriptors() const { return m_AnimatedPositionDescriptors; }
	inline auto& GetAnimatedPositionWriteDescriptors() const { return m_AnimatedPositionWriteDescriptors; }

	nvrhi::IBuffer* GetLightBuffer() const { return m_LightBuffer.current(); }
	nvrhi::IBuffer* GetLightRemapBuffer() const { return m_LightRemapBuffer.current(); }
	nvrhi::IBuffer* GetMeshBuffer() const { return m_MeshManager->GetMeshBuffer(); }
	nvrhi::IBuffer* GetInstanceBuffer() const { return m_InstanceBuffer.current(); }
	nvrhi::IBuffer* GetInstanceBoundBuffer() const { return m_InstanceBoundBuffer.current(); }
	nvrhi::IBuffer* GetInstanceLightList() const { return m_InstanceLightList.current(); }
	nvrhi::IBuffer* GetInstanceLightCounter() const { return m_InstanceLightCounter.current(); }
	nvrhi::IBuffer* GetTransformBuffer() const { return m_MeshManager->GetTransformBuffer(); }
	nvrhi::IBuffer* GetMeshSlotRemapBuffer() const { return m_MeshSlotRemapBuffer.current(); }
	const uint32_t* GetMeshSlotRemapData() const { return m_MeshSlotRemapData.data(); }
	nvrhi::IBuffer* GetPropertiesBuffer() const { return m_MeshManager->GetPropertiesBuffer(); }
	nvrhi::IBuffer* GetMaterialBuffer() const { return m_MaterialManager->GetBuffer(); }

	inline auto& GetMeshManager() const { return m_MeshManager; }
	inline auto& GetBLASManager() const noexcept { return m_BLASManager; }
	inline auto& GetOmmManager() const noexcept { return m_OmmManager; }
	inline auto& GetMaterialDescriptors() const { return m_MaterialManager->GetDescriptors(); }

	inline const auto& GetDirectMeshes() { return m_Meshes; }

	// CERT holds a visible mesh for this geometry. Read on the render thread outside SceneGraph::Update.
	bool HasVisibleMesh(RE::BSGeometry* geometry) const;

	inline const auto& GetOwnerClusters() { return m_OwnerClusters; }
	inline const auto& GetOrphanClusters() { return m_OrphanClusters; }
	inline const auto& GetSubIndexSegmentClusters() { return m_SubIndexSegmentClusters; }
	inline const auto& GetGrassGroupClusters() { return m_GrassGroupClusters; }
	inline const auto& GetGrassGroupMeshes() { return m_GrassGroupMeshes; }
	inline const auto& GetAllClusters() { return m_AllClusters; }
	inline ThreadPool* GetThreadPool() const { return m_ThreadPool.get(); }
	
	// Per-segment cluster helper, called by SubIndexMesh when it creates a SubIndexSegmentMesh child
	// The segment is the unique key into m_SubIndexSegmentClusters
	BLASCluster* GetOrCreateSegmentCluster(SubIndexSegmentMesh* segment, RE::TESObjectREFR* owner);

	// Drops a destroyed segment's cluster now, so a new segment allocated at the same address can't reuse it
	void RemoveSegmentCluster(SubIndexSegmentMesh* segment);

	// Builds/refits the per-owner BLAS clusters; called from the SceneTLAS pass before the TLAS build.
	void BuildClusters(nvrhi::ICommandList* commandList);

	auto GetMaterial(RE::BSShaderProperty* shaderProperty) { return m_MaterialManager->Get(shaderProperty); }

	inline auto& GetLandLODMeshUpdates() { return m_LandLODMeshUpdates; }

	inline auto& GetLights() { return m_Lights; }
	inline auto& GetLightData() { return m_LightData; }

	inline auto& GetNumMeshesFrame() const { return m_NumMeshes; }
	inline auto& GetNumInstancesFrame() const { return m_NumInstances; }

	inline auto& GetTextureManager() { return m_TextureManager; }

	inline auto& GetCamera() const  { return m_Camera; }

	inline const auto& GetDrawFirstPerson() const { return m_DrawFirstPerson; }
	inline bool BuildsAccelStructs() const { return m_BuildsAccelStructs; }

	// Adds the cluster to this frame's Phase G. Called from worker threads.
	void QueueCluster(BLASCluster* cluster);

	// A cluster lost its last mesh: Phase F has to look for empty ones. Called from worker threads.
	inline void MarkEmptyClusters() { m_HasEmptyClusters.store(true, std::memory_order_relaxed); }

	inline const auto& GetLODClipVolume() const { return m_LODClipVolume; }
	// World transform of first person geometry, from its transform in first person space
	float3x4 GetFirstPersonTransform(const RE::NiTransform& transform) const;

	inline const auto& GetUpdateTimings() const { return m_UpdateTimings; }
	
	void OnDestroy(RE::BSTriShape* bsTriShape);

	void UpdateDynamicData(RE::BSDynamicTriShape* bsDynamicTriShape);

	void Update(nvrhi::ICommandList* commandList);
	void UpdateLights(nvrhi::ICommandList* commandList);

	// Update Camera reference
	void UpdateCamera();

	bool TryMaintenanceRebuild(uint64_t frameIndex);

	void ReleaseTexture(RE::BSGraphics::Texture* texture);
	void ReleaseTexture(ID3D11Resource* d3d11Resource);

	// The game loaded new textures into the material (hooks, any thread)
	void OnMaterialTexturesLoaded(RE::BSShaderMaterial* shaderMaterial);

	uint32_t AllocateMeshIndex();
	uint32_t AllocateGeometryIndex();

	void WriteTransformData(uint32_t index, const float3x4& transform, const float3x4& prevTransform);
	
	void ProcessPendingMeshDestroys(uint64_t completedFence);
	void GetPendingMeshMemoryStats(uint32_t& outPendingCount, uint64_t& outPendingBytes) const;

	InstancedData* GetOrCreateInstancedData(RE::BSTriShape* a_geometry);

#if defined(SKYRIM)
	void UpdateInstancedData(RE::BSMultiStreamInstanceTriShape* a_geometry, uint32_t a_count, const void* a_data, uint32_t a_strideBytes);
	void ClearInstancedData(RE::BSMultiStreamInstanceTriShape* a_geometry);

	void AddGrassGroup(RE::BSMultiStreamInstanceTriShape* a_geometry, RE::BSMultiStreamInstanceTriShape::InstanceGroup* a_instanceGroup);
	void RemoveGrassGroup(RE::BSMultiStreamInstanceTriShape* a_geometry, RE::BSMultiStreamInstanceTriShape::InstanceGroup* a_instanceGroup);
#endif
	void UpdateGrassMeshes(nvrhi::ICommandList* commandList);
private:
	eastl::vector<PassTiming> m_UpdateTimings;

	struct PendingDestroy
	{
		eastl::unique_ptr<BaseMesh> mesh;
		uint64_t fenceValue;
	};
	eastl::vector<PendingDestroy> m_PendingMeshDestroy;

	// Removes the mesh from its cluster and m_Meshes; the object is released once the GPU passes fence.
	// Hides a mesh the game no longer draws and takes it out of its cluster
	void HideMesh(BaseMesh* mesh);

	void AddOffScreenMesh(BaseMesh* mesh, uint32_t lastVisitedFrame);

	// Drops the entries that left the list, and hides the meshes the walk should have reached this frame
	uint32_t UpdateOffScreenMeshes(bool skipOffScreen);

	void RetireMesh(decltype(m_Meshes)::iterator it, uint64_t fence);
};
