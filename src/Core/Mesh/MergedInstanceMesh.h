#pragma once

#include "Core/Mesh/BaseMesh.h"
#include "Types/RE/GrassInstanceData.h"
#include "Framework/DescriptorTableManager.h"

// One engine grass group baked into a single BLAS with a single geometry: the blade indices replicated per
// instance over group-space swayed positions, so per-frame wind refits cost one geometry. Shading keeps
// using the native blade buffers and the per-instance transforms in the instance transform pool; it
// recovers the instance and blade triangle from the hit primitive index (primitive / T, primitive % T).
// Swayed positions live in a float4 buffer in the dynamic position table:
// [blade-space current N*V | blade-space previous N*V | group-space current N*V], written by VertexAnimation.
class MergedInstanceMesh : public BaseMesh
{
public:
	MergedInstanceMesh(
		RE::BSTriShape* a_sourceShape,
		const eastl::vector<RE::GrassInstanceData>& a_instances,
		bool a_uniformScale,
		nvrhi::ICommandList* a_commandList);

	~MergedInstanceMesh() override;

	bool IsMergedInstance() const override { return true; }
	uint32_t GetInstanceTransformBase() const override { return m_InstanceTransformBase; }
	uint32_t GetInstanceCount() const override { return m_InstanceCount; }

	uint16_t GetIndexID([[maybe_unused]] size_t geometryIndex) const override { return static_cast<uint16_t>(m_IndexBuffer.m_Descriptor.Get()); }
	uint16_t GetVertexID() const override { return static_cast<uint16_t>(m_VertexBuffer.m_Descriptor.Get()); }

	void Update(nvrhi::ICommandList* a_commandList) override;

	// Queues the per-frame grass wind evaluation; marks the mesh vertex-dirty when it ran.
	// Only reads cached group data and global game state: the source shape may already be destroyed.
	struct WindFrame
	{
		float strength;            // Scales the periodic sway
		float offset = 0.0f;       // Constant lean
		float frequency = 0.4f;
		float2 direction = {};     // Fallout 4: direction in the shape's model space
		float timerScale;
		RE::NiPoint3 cameraPosition;
		float maxDistance;
	};

	// Per-frame inputs shared by every grass group, gathered once by the caller.
	static WindFrame GetWindFrame();

	void UpdateWind(const WindFrame& a_frame);

	// Called per frame by the scene graph, Update only runs once
	using BaseMesh::UpdateMaterial;

	bool IsUpdatable() const override { return m_WindPositionBuffer != nullptr; }
	uint32_t GetDynamicIndex() const override { return m_WindPositionBuffer ? m_DynamicDescriptor.Get() : 0u; }
	uint16_t GetMeshDataFlags() const override;
	ShadingGeometry GetShadingGeometry() const override;
	void CollectOwnedBuffers(OwnedBufferStats& stats) const override;

private:
	bool CreateGroupGeometry(RE::BSTriShape* a_sourceShape, uint16_t a_vertexStride);

	BufferDescriptor m_IndexBuffer;
	BufferDescriptor m_VertexBuffer;

	uint32_t m_InstanceTransformBase = UINT32_MAX;
	uint32_t m_InstanceCount = 0;
	uint32_t m_VertexCount = 0;
	uint32_t m_TriangleCount = 0;

	// Swayed positions (float4): blade-space current, blade-space previous, group-space current.
	nvrhi::BufferHandle m_WindPositionBuffer;
	DescriptorHandle m_DynamicDescriptor;

	// BLAS indices: blade indices replicated per instance (32-bit), expanded once on the GPU from the native
	// indices, which get a copy-table slot of their own.
	nvrhi::BufferHandle m_GroupIndexBuffer;
	DescriptorHandle m_IndexCopyDescriptor;
	bool m_NeedsIndexInit = true;

	// Inverse shape-local transform (recovers vanilla InstanceData1.xy from the pool transforms).
	float3x4 m_InverseShapeLocal = Constants::kIdentityTransform;

	// Model space X and Y axes in instance pool space, Fallout 4's wind direction changes at runtime.
	float3 m_WindAxisX = float3(1.0f, 0.0f, 0.0f);
	float3 m_WindAxisY = float3(0.0f, 1.0f, 0.0f);

	// Cached at creation from the source shape (constant for the group): grass type wave period and the wind
	// direction in instance pool space.
	float m_WavePeriod = 0.0f;
	float3 m_WindDirection = float3(0.0f, 0.0f, 0.0f);

	float m_PrevWindTimer = 0.0f;
	bool m_WindActive = false;
	bool m_NeedsWindInit = true;
};
