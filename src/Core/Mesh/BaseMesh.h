#pragma once

#include "Constants.h"
#include "Core/DirtyFlags.h"
#include "Core/Material/MaterialBase.h"
#include "Core/Skyrim/Properties.h"
#include "Framework/DescriptorTableManager.h"
#include "Interop/LandLODUpdate.hlsli"
#include "Mesh.hlsli"
#include "Transform.hlsli"
#include "Util.h"

class SkinnedMesh;
class DynamicMesh;
class BLASCluster;
struct OmmResource;

struct GeometryEntry {
	nvrhi::rt::GeometryDesc desc;
	uint16_t geometryIndex;
};

class BaseMesh
{
public:
	struct BufferDescriptor {
		nvrhi::BufferHandle m_Buffer = nullptr;
		DescriptorHandle m_Descriptor;
		uint64_t m_Offset;

		// Keeps the source D3D11 buffer (and its DXVK VkBuffer) alive; the Vulkan handle is non-owning.
		winrt::com_ptr<ID3D11Buffer> m_SourceBuffer;
	};

	enum class State : uint8_t
	{
		None = 0,
		Hidden = 1 << 0,
		Detached = 1 << 1,
		DismemberHidden = 1 << 2,
		SubIndexHidden = 1 << 3,
		Destroyed = 1 << 4,
		AlphaHidden = 1 << 5
	};

	enum class Type : uint8_t
	{
		Base,
		Default,
		Skinned,
		Dynamic,
		SubIndex,
		Instanced,
		MergedInstance,
		TreeAnim
	};

	enum class Flags : uint8_t
	{
		None = 0,
		LandLOD4 = 1 << 0,
		DismemberSkinInstance = 1 << 1,
		Eyes = 1 << 2,
		Alpha = 1 << 3,
		FirstPerson = 1 << 4,
	};

	virtual ~BaseMesh();

	// Constructs the appropriate mesh type (Mesh, SkinnedMesh, DismemberMesh or DynamicMesh) for the given geometry.
	static eastl::unique_ptr<BaseMesh> Create(RE::BSTriShape* bsTriShape, nvrhi::ICommandList* commandList);

	// Returns true if the hidden state changed (which flags the mesh structurally dirty).
	virtual void SetHidden(bool hidden);

	void SetAlphaHidden(bool alphaHidden);

	bool IsHidden() const;
	bool IsReady() const { return m_IsReady; }

	virtual void OnDestroy();

	// The game buffers a mesh was built from. Fallout 4 pools geometry, so a shape whose renderer
	// data or buffers change after creation leaves us reading pool memory that may now hold other data.
	struct SourceBuffers
	{
		const void* rendererData = nullptr;
		const void* vertexBuffer = nullptr;
		const void* indexBuffer = nullptr;
		uint32_t vertexOffset = 0;
		uint32_t indexOffset = 0;

		bool operator==(const SourceBuffers&) const = default;
	};

	static SourceBuffers ReadSourceBuffers(RE::BSTriShape* bsTriShape);
	const SourceBuffers& GetSourceBuffers() const { return m_SourceBuffers; }

	virtual SkinnedMesh* AsSkinnedMesh() { return nullptr; }

	virtual DynamicMesh* AsDynamicMesh() { return nullptr; }

	virtual class SubIndexMesh* AsSubIndexMesh() { return nullptr; }
	virtual class InstancedMesh* AsInstancedMesh() { return nullptr; }
	virtual class MultiStreamInstanceMesh* AsMultiStreamInstanceMesh() { return nullptr; }

	struct OwnedBufferStats
	{
		uint32_t skinnedMeshCount = 0;
		uint64_t skinnedLiveVertexBytes = 0;
		uint64_t skinnedPrevPositionBytes = 0;

		uint32_t dynamicMeshCount = 0;
		uint64_t dynamicLiveBytes = 0;
		uint64_t dynamicOriginalBytes = 0;

		uint32_t landLODMeshCount = 0;
		uint64_t landLODLiveVertexBytes = 0;

		uint32_t treeAnimMeshCount = 0;
		uint64_t treeAnimLiveVertexBytes = 0;
		uint64_t treeAnimPrevPositionBytes = 0;

		// Pre-skin positions written by VertexAnimation (skinned trees, dynamic meshes).
		uint64_t animatedPositionBytes = 0;

		// Per-instance swayed grass positions (current + previous).
		uint32_t grassWindMeshCount = 0;
		uint64_t grassWindPositionBytes = 0;
	};

	virtual void CollectOwnedBuffers(OwnedBufferStats&) const {}

	// True for meshes that pack N instances into one BLAS (one geometry desc per instance) and
	// resolve the per-instance transform at hit time from the instance transform buffer.
	virtual bool IsMergedInstance() const { return false; }
	bool IsGroupedInstance() const { return IsMergedInstance(); }
	virtual uint32_t GetInstanceTransformBase() const { return 0; }
	virtual uint32_t GetInstanceCount() const { return 0; }

	// Merged-instance meshes only: MeshData::Flags and the native per-instance geometry shading reads
	// (their single BLAS geometry spans every instance with its own index/position buffers).
	struct ShadingGeometry
	{
		uint32_t vertexCount;
		uint32_t triangleCount;
		uint32_t indexOffset;
		uint32_t vertexOffset;
	};

	virtual uint16_t GetMeshDataFlags() const { return 0; }
	virtual ShadingGeometry GetShadingGeometry() const { return {}; }
	uint32_t GetGrassTransformBase() const { return GetInstanceTransformBase(); }
	uint32_t GetGrassInstanceCount() const { return GetInstanceCount(); }

	// Bindless slot of the live (skinned) dynamic float4 position buffer; 0 for non-dynamic meshes.
	virtual uint32_t GetDynamicIndex() const { return 0; }

	// CPU-side per-frame update: detect whether the mesh's geometry data changed (lazy),
	// sync cluster transforms, and populate any traversal-time data.
	// Returns true if changed (so the owning cluster is flagged for refit). No-op for static meshes.
	virtual void Update(nvrhi::ICommandList* commandList);

	// Raster only: whether this frame's Update can be left out because no raster view (main camera, shadow maps) can
	// draw the mesh. Nothing traces it then, and the next Update brings everything up to date.
	bool CanSkipUpdate() const;

	// Whether the mesh can stay registered while the walk skips it off screen (SceneGraph::m_OffScreenMeshes)
	bool CanStayOffScreen() const;

	// Called instead of Update, with the shape still there to read
	void SkipUpdate();

	// The mesh stops being updated: the first Update afterwards starts without motion history.
	// Doesn't touch game objects, which can be gone by now.
	virtual void Suspend();

	// Bound of the cluster at the last visit
	const RE::NiBound& GetClusterBound() const { return m_ClusterBound; }
	void SetClusterBound(const RE::NiBound& bound) { m_ClusterBound = bound; }

	// Index in SceneGraph::m_OffScreenMeshes, UINT32_MAX when it isn't there
	uint32_t GetOffScreenIndex() const { return m_OffScreenIndex; }
	void SetOffScreenIndex(uint32_t index) { m_OffScreenIndex = index; }

	// Current bound of the cluster the mesh belongs to: its owner's, or its own without one
	const RE::NiBound& GetLiveClusterBound() const;

	// Propagates dirty flags to the owning cluster and clears them.
	// Must be called after Update() each frame.
	virtual void CommitDirtyFlags();

	// True for meshes whose vertex data changes per frame, so their cluster BLAS must be refit.
	virtual bool IsUpdatable() const { return false; }

	bool IsTwoSided();

	// Returns the mesh's geometry entries (desc + geometry slot index).
	// Mesh holds a single entry; SkinnedMesh/DynamicMesh hold one per partition.
	virtual const eastl::vector<GeometryEntry>& GetGeometryEntries() const { return m_GeometryEntries; }

	RE::BSTriShape* GetTriShape() const { return m_BSTriShape; }

	BLASCluster* GetCluster() const { return m_Cluster; }
	void SetCluster(BLASCluster* cluster) { m_Cluster = cluster; }

	const eastl::string& GetName() const { return m_Name; }

	Type GetType() const { return m_Type; }

	RE::TESObjectREFR* GetOwner() const { return m_Owner; }

	RE::TESObjectREFR* GetPrevOwner() const { return m_PrevOwner; }

	// Stores the owner pointer for grouping/comparison only (never dereferenced); returns true if it changed.
	bool SetOwner(RE::TESObjectREFR* owner);

	// Some eye meshes use EnvironmentMap shader instead of Eye shader
	// Detect them by comparing geometry name to headpart name
	void SetEyeFlag();

	const float3x4& GetTransform() const { return m_Transform; }

	const float3x4& GetPrevTransform() const { return m_PrevTransform; }

	const RE::NiTransform& GetWorld() const noexcept { return m_World; }

	uint16_t GetMeshIndex() const { return m_MeshIndex; }

	const auto& GetWorldBound() const { return m_WorldBound; }
	// Mesh-local bounding sphere, a radius of 0 when the vertices move or the mesh has none
	const float4& GetModelBound() const { return m_ModelBound; }

	// LOD geometry whose bound reaches into the active LOD clip volume
	bool TouchesLODClipVolume(const Util::Adapter::LODClipVolume& volume) const;
	
	const Properties& GetProperties() const { return m_Properties; }
	const eastl::shared_ptr<MaterialBase>& GetMaterial() const { return m_Material; }
	
	CESEAdapter::REX::EnumSet<DirtyFlags> GetDirtyFlags() const { return m_DirtyFlags; }

	void WriteProperties() const;

	void MarkDirty(DirtyFlags flag);

	uint64_t GetVertexDescRaw() const { return *reinterpret_cast<const uint64_t*>(&m_VertexDesc); }

	void SetLastVisitedFrame(uint64_t f) { m_LastVisitedFrame = f; }
	uint64_t GetLastVisitedFrame() const { return m_LastVisitedFrame; }

	CESEAdapter::REX::EnumSet<Flags> GetFlags() const { return m_Flags; }
	bool HasFlag(Flags f) const { return m_Flags.all(f); }

	// Per-geometry index buffer descriptor index (into the Triangles bindless table).
	virtual uint16_t GetIndexID(size_t geometryIndex) const = 0;

	// Vertex buffer descriptor index (into the Vertices bindless table); shared across the mesh's geometries.
	virtual uint16_t GetVertexID() const = 0;

	// Allocated geometry index for the i-th geometry entry (accounts for SkinnedMesh visibility filtering).
	virtual uint16_t GetGeometryIndex(size_t i) const {
		return i < m_GeometryEntries.size() ? m_GeometryEntries[i].geometryIndex : UINT16_MAX;
	}

	uint64_t GetOmmHash() const noexcept { return m_OmmHash; }
	void SetOmmHash(uint64_t hash) noexcept { m_OmmHash = hash; }

	const std::shared_ptr<OmmResource>& GetOmmResource() const noexcept { return m_OmmResource; }

protected:

	static eastl::string MakeDebugName(RE::BSTriShape* bsTriShape);

	static bool ValidateCounts(uint32_t numTriangles, uint32_t numVertices);

	static BufferDescriptor CreateIndexBuffer(RE::BSGraphics::TriShape* triShape);

#if defined(FALLOUT4)
	static BufferDescriptor CreateIndexBuffer(RE::BSGraphics::IndexBuffer* indexBuffer);
#endif

	static BufferDescriptor CreateVertexBuffer(RE::BSGraphics::TriShape* triShape);

	// Wraps a DXVK-interop Vulkan buffer imported from a D3D11 buffer.
	static BufferDescriptor CreateVulkanBuffer(
		ID3D11Buffer* buffer11,
		const char* debugName,
		const char* logContext,
		const char* resourceKind,
		DescriptorTableManager* descriptorTable);

	// Records the resource behind an index descriptor for the raster's indexed draws (IndexPools)
	static void RegisterIndexPool(const BufferDescriptor& buffer, ID3D12Resource* resource);

	// Wraps a native D3D12 resource, validating it against the D3D11 description.
	static BufferDescriptor CreateDX12Buffer(
		ID3D12Resource* resourceDX12,
		ID3D11Buffer* buffer11,
		const char* debugName,
		const char* logContext,
		const char* resourceKind,
		DescriptorTableManager* descriptorTable,
		uint64_t offset);

	static nvrhi::rt::GeometryDesc MakeGeometryDesc(
		nvrhi::IBuffer* indexBuffer, uint64_t indexOffset, uint32_t indexCount,
		nvrhi::IBuffer* vertexBuffer, uint64_t vertexOffset, uint16_t vertexStride, uint32_t vertexCount,
		uint32_t transformIndex, nvrhi::Format vertexFormat = nvrhi::Format::RGB32_FLOAT);

	static nvrhi::rt::GeometryDesc MakeGeometryDesc(
		nvrhi::IBuffer* indexBuffer, uint64_t indexOffset, uint32_t indexCount,
		nvrhi::IBuffer* vertexBuffer, uint64_t vertexOffset, uint16_t vertexStride, uint32_t vertexCount,
		nvrhi::IBuffer* transformBuffer, uint64_t transformOffset,
		nvrhi::Format vertexFormat = nvrhi::Format::RGB32_FLOAT);

	void CreateMaterial();
	void UpdateMaterial();

	bool AllocateMeshIndex();

	uint16_t AllocateGeometryIndex();

	void WriteTransform() const;

	void ClearDirtyFlags() { m_DirtyFlags.reset(); }

	eastl::string m_Name;

	RE::BSTriShape* m_BSTriShape = nullptr;

	SourceBuffers m_SourceBuffers;

	RE::TESObjectREFR* m_Owner = nullptr;

	RE::TESObjectREFR* m_PrevOwner = nullptr;

	eastl::vector<GeometryEntry> m_GeometryEntries;

	// Back-pointer to the BLAS cluster this mesh belongs to; set by AddMember, used for fast removal.
	BLASCluster* m_Cluster = nullptr;

	// Cached world transform from BSTriShape, refreshed in Update().
	RE::NiTransform m_World = RE::NiTransform();
	float3x4 m_Transform = Constants::kIdentityTransform;
	float3x4 m_PrevTransform = Constants::kIdentityTransform;
	bool m_NeedsPrevInit = true;

	RE::NiBound m_ClusterBound;
	uint32_t m_OffScreenIndex = UINT32_MAX;

	uint16_t m_MeshIndex = UINT16_MAX;
	bool m_IsReady = false;

	RE::NiBound m_WorldBound;
	float4 m_ModelBound{};

	mutable uint64_t m_LastVisitedFrame = Constants::INVALID_FRAME_INDEX;

	// Native 64-bit vertex descriptor (RE::BSGraphics::VertexDesc) for MeshData::Flags.
	RE::BSGraphics::VertexDesc m_VertexDesc;

	// Mesh-owned dirty state consumed by the owning BLASCluster (Visibility => rebuild, Transform/Vertex => refit).
	CESEAdapter::REX::EnumSet<DirtyFlags> m_DirtyFlags = DirtyFlags::Visibility;

	CESEAdapter::REX::EnumSet<State> m_State = State::None;

	Type m_Type = Type::Base;
	CESEAdapter::REX::EnumSet<Flags> m_Flags = Flags::None;

	// Prevents BSTriShape being destroyed mid-usage
	std::mutex m_BSTriShapeMutex;

	// Shader and Alpha properties
	Properties m_Properties;

	eastl::shared_ptr<MaterialBase> m_Material;

	// Shader material m_Material was built from. The game can replace the property's material (skin tint,
	// BGSM swaps, cloned materials); UpdateMaterial re-acquires m_Material when the property no longer holds it.
	RE::BSShaderMaterial* m_SourceMaterial = nullptr;
	std::shared_ptr<OmmResource> m_OmmResource;
	uint64_t m_OmmHash = 0;

	void SetupOpacityMicromap(nvrhi::ICommandList* commandList);
};
