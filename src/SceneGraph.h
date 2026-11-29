#pragma once

#include "Core/Mesh/BaseMesh.h"
#include "Core/BLASCluster.h"
#include "Core/ThreadPool.h"

#include "Core/MeshManager.h"
#include "Core/BLASManager.h"
#include "Core/OmmManager.h"
#include "core/Light.h"
#include "core/MaterialManager.h"
#include "Core/TextureManager.h"

#include "Light.hlsli"
#include "ShadowMaskData.hlsli"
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
class ParallelTriShapeWalker;

class SceneGraph
{
	friend class ParallelTriShapeWalker;

	RE::NiCamera* m_Camera = nullptr;
	bool m_DrawFirstPerson = false;

	// Captured once per update so meshes, clusters and the shader constants agree on it
	Util::Adapter::LODClipVolume m_LODClipVolume;
	// First person geometry is placed at eye + A * (p - firstPersonCamera), see UpdateCamera
	DirectX::XMFLOAT3X3 m_FirstPersonFOVCorrection{ 1.0f, 0.0f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, 0.0f, 1.0f };
	RE::NiPoint3 m_FirstPersonEye = Util::Adapter::GetNiPoint3Zero();
	RE::NiPoint3 m_FirstPersonCamera = Util::Adapter::GetNiPoint3Zero();

	ankerl::unordered_dense::map<RE::BSTriShape*, eastl::unique_ptr<BaseMesh>> m_Meshes;
	eastl::vector<BaseMesh*> m_CurrentVisible;
	eastl::vector<BaseMesh*> m_PreviousVisible;

	// One BLAS instance per owner reference
	ankerl::unordered_dense::map<RE::TESObjectREFR*, eastl::unique_ptr<BLASCluster>> m_OwnerClusters;

	// Meshes without an owner get a degenerate per-mesh cluster
	ankerl::unordered_dense::map<RE::BSTriShape*, eastl::unique_ptr<BLASCluster>> m_OrphanClusters;

	// One BLAS instance per SubIndexMesh segment
	// Each SubIndexSegmentMesh lives in its own cluster so it gets its own BLAS
	ankerl::unordered_dense::map<SubIndexSegmentMesh*, eastl::unique_ptr<BLASCluster>> m_SubIndexSegmentClusters;

	eastl::vector<BLASCluster*> m_AllClusters;

	// Phase G scratch (sized to m_AllClusters each frame): one entry per cluster with its counts and
	// assigned mesh/instance base offsets. firstMesh/firstInstance = UINT32_MAX mark an invalid
	// (skipped/overflowed) cluster.
	struct ClusterWork
	{
		uint32_t meshCount = 0;
		uint32_t instanceCount = 0;
		uint32_t firstMesh = UINT32_MAX;
		uint32_t firstInstance = UINT32_MAX;
	};
	eastl::vector<ClusterWork> m_ClusterWork;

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

	// Engine shadow mask channel (BSShadowLight::maskIndex) -> light buffer index, or a ShadowMaskChannel sentinel
	eastl::array<uint32_t, ShadowMaskChannel::Count> m_ShadowMaskChannels;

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
	};
	std::vector<WorkerSlot> m_WorkerSlots;  // std::vector: our EASTL allocator ignores alignment
	eastl::vector<eastl::pair<RE::NiAVObject*, RE::TESObjectREFR*>> m_ForkedChildren;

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
		RE::BSMultiStreamInstanceTriShape::InstanceGroup* instanceGroup = nullptr;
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

#if defined(FALLOUT4)
	// Far grass shapes from Community Shaders' Better Grass, never captured. Guarded by m_GrassMutex.
	eastl::unordered_set<RE::BSTriShape*> m_FarGrassShapes;
#endif

	// Set while groups are left out because the instance transform pool is full, so it's only logged once
	bool m_InstanceTransformPoolFull = false;

	// One baked mesh + orphan BLAS cluster per captured group. Render-thread only.
	eastl::unordered_map<uint64_t, eastl::unique_ptr<BaseMesh>> m_GrassGroupMeshes;
	eastl::unordered_map<uint64_t, eastl::unique_ptr<BLASCluster>> m_GrassGroupClusters;
	uint64_t m_NextGrassGroupSerial = 1;

	BLASCluster* GetOrCreateGrassCluster(uint64_t a_serial);

public:
	void Initialize();

	inline auto& GetTriangleDescriptors() const { return m_TriangleDescriptors; }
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
	nvrhi::IBuffer* GetPropertiesBuffer() const { return m_MeshManager->GetPropertiesBuffer(); }
	nvrhi::IBuffer* GetMaterialBuffer() const { return m_MaterialManager->GetBuffer(); }

	inline auto& GetMeshManager() const { return m_MeshManager; }
	inline auto& GetBLASManager() const noexcept { return m_BLASManager; }
	inline auto& GetOmmManager() const noexcept { return m_OmmManager; }
	inline auto& GetMaterialDescriptors() const { return m_MaterialManager->GetDescriptors(); }

	inline const auto& GetDirectMeshes() { return m_Meshes; }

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
	inline const auto& GetShadowMaskChannels() const { return m_ShadowMaskChannels; }

	inline auto& GetNumMeshesFrame() const { return m_NumMeshes; }
	inline auto& GetNumInstancesFrame() const { return m_NumInstances; }

	inline auto& GetTextureManager() { return m_TextureManager; }

	inline auto& GetCamera() const  { return m_Camera; }

	inline const auto& GetDrawFirstPerson() const { return m_DrawFirstPerson; }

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
#endif

	void AddGrassGroup(RE::BSMultiStreamInstanceTriShape* a_geometry, RE::BSMultiStreamInstanceTriShape::InstanceGroup* a_instanceGroup);
#if defined(FALLOUT4)
	void OnGrassTypeLoaded(RE::BSMultiStreamInstanceTriShape* a_geometry, uint32_t a_grassID);
#endif
	void RemoveGrassGroup(RE::BSMultiStreamInstanceTriShape* a_geometry, RE::BSMultiStreamInstanceTriShape::InstanceGroup* a_instanceGroup);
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
	void RetireMesh(decltype(m_Meshes)::iterator it, uint64_t fence);
};
