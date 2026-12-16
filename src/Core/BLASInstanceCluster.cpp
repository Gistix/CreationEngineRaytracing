#include "Core/BLASInstanceCluster.h"
#include "Scene.h"
#include "SceneGraph.h"
#include "Util.h"
#include "Types/InstanceMask.h"

#include <cassert>

BLASInstanceCluster::BLASInstanceCluster(RE::TESObjectREFR* owner) : 
	BLASCluster(owner)
{
	m_Name = { "Instance BLAS" };

	m_Transform = Constants::kIdentityTransform;
	m_PrevTransform = Constants::kIdentityTransform;
	m_NeedsPrevInit = false;
}

uint32_t BLASInstanceCluster::GetInstanceCount() const
{
	if (!Valid())
		return 0;

	return m_Members.front()->AsInstancedMesh()->GetInstanceCount();
}

uint32_t BLASInstanceCluster::Update()
{
	assert(m_Members.size() == 1); // single multi-instance mesh per instance cluster

	const uint32_t meshCount = BLASCluster::Update();

	// Multi-instance geometry should not be frustum-culled as a single point at origin
	m_Flags.reset(Flags::FrustumCulled);

	// The instances are the mesh's, which this cluster doesn't track
	m_InstanceChanged = true;

	m_IsValid = (meshCount > 0) && (m_Members.front()->AsInstancedMesh()->GetInstanceCount() > 0);

	return meshCount;
}

void BLASInstanceCluster::WriteInstanceDescs(nvrhi::rt::InstanceDesc* outDescs, nvrhi::rt::AccelStructHandle* outBLAS, uint32_t count) const
{
	auto* blas = GetBLAS();
	const uint64_t blasAddress = blas ? blas->getDeviceAddress() : 0;

	const auto& instances = m_Members.front()->AsInstancedMesh()->GetInstances();
	const uint32_t instCount = std::min(count, static_cast<uint32_t>(instances.size()));

	for (uint32_t i = 0; i < instCount; i++) {
		outDescs[i] = nvrhi::rt::InstanceDesc()
			.setInstanceID(m_InstanceIndex + i)
			.setInstanceMask(InstanceMask::Default)
			.setTransform(instances[i].transform.f)
			.setFlags(nvrhi::rt::InstanceFlags::TriangleCullDisable);
		outDescs[i].blasDeviceAddress = blasAddress;
		outBLAS[i] = blas;
	}

	// Reserved slots without an instance (or without a BLAS) stay in the TLAS as inactive instances
	for (uint32_t i = instCount; i < count; i++) {
		outDescs[i] = nvrhi::rt::InstanceDesc();
		outBLAS[i] = nullptr;
	}
}

void BLASInstanceCluster::WriteInstanceData(uint32_t firstMesh, uint32_t meshCount, InstanceData* outInstances, float4* outBounds) const
{
	if (!outInstances)
		return;

	const auto& instances = m_Members.front()->AsInstancedMesh()->GetInstances();
	const uint32_t instCount = static_cast<uint32_t>(instances.size());

	const float3 center = Util::Math::Float3(m_WorldBound.center);
	const float4 bound(center.x, center.y, center.z, Util::Adapter::GetNiBoundRadius(m_WorldBound));

	for (uint32_t i = 0; i < instCount; i++) {
		InstanceData& data = outInstances[i];
		data.Transform = instances[i].transform;
		data.PrevTransform = instances[i].prevTransform;
		data.LightData = {};
		data.FirstGeometryID = firstMesh;
		data.NumGeometry = meshCount;
		data.Alpha = instances[i].alpha;

		if (outBounds)
			outBounds[i] = bound;
	}
}
