#pragma once

#include "Renderer.h"
#include "Core/Mesh/BaseMesh.h"
#include "Core/BLASCluster.h"
#include "Core/Mesh/SubIndexSegmentMesh.h"
#include "Scene.h"
#include "Events/ITLASUpdateListener.h"

class TopLevelAS
{
	eastl::array<nvrhi::rt::AccelStructHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_Handle;
	eastl::array<nvrhi::BufferHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_InstanceBuffer;
	eastl::array<eastl::vector<nvrhi::rt::AccelStructHandle>, Constants::MAX_FRAMES_IN_FLIGHT> m_BLASRefs;
	eastl::vector<nvrhi::rt::InstanceDesc> m_InstanceDescs;
	uint32_t m_NumInstances[Constants::MAX_FRAMES_IN_FLIGHT] = {0};

	// Instances written by each ParallelFor task, one cache line apiece
	struct WrittenCount
	{
		uint32_t count = 0;
		uint8_t padding[60] = {};
	};
	std::vector<WrittenCount> m_WrittenPerTask;

	eastl::vector<ITLASUpdateListener*> m_Listeners;

	void NotifyResized()
	{
		for (auto& listener : m_Listeners)
			listener->OnTLASResized(*this);
	}

public:
	nvrhi::rt::IAccelStruct* GetHandle()
	{
		return m_Handle[Renderer::GetSingleton()->GetCurrentSlot()];
	}

	uint32_t GetCurrentInstanceCount() const { return static_cast<uint32_t>(m_InstanceDescs.size()); }
	uint32_t GetMaxInstances(uint32_t slot) const { return slot < Constants::MAX_FRAMES_IN_FLIGHT ? m_NumInstances[slot] : 0; }
	uint64_t GetTotalBufferSize() const
	{
		uint64_t total = 0;
		for (const auto& handle : m_Handle) {
			if (handle) {
				total += handle->getBufferSize();
			}
		}
		return total;
	}

	void AddListener(ITLASUpdateListener* listener)
	{
		m_Listeners.push_back(listener);
	}

	void RemoveListener(ITLASUpdateListener* listener)
	{
		eastl::erase(m_Listeners, listener);
	}

	void Update(nvrhi::ICommandList* commandList, const eastl::vector<BLASCluster*>& clusters)
	{
		auto* scene = Scene::GetSingleton();
		auto* sceneGraph = scene->GetSceneGraph();

		// Phase G gave every valid cluster a contiguous instance range [GetInstanceIndex(), + GetInstanceCount()),
		// so each cluster writes its own slots and the array is filled in parallel with no ordering pass.
		const uint32_t meshInstances = sceneGraph->GetNumInstancesFrame();
#if defined(FALLOUT4)
		// Decal boxes go after the meshes, their instance IDs index the decal buffer instead
		const auto& decalManager = sceneGraph->GetDecalManager();
		const uint32_t topLevelInstances = meshInstances + decalManager->GetNumInstances();
#else
		const uint32_t topLevelInstances = meshInstances;
#endif
		const auto ringSlot = Renderer::GetSingleton()->GetCurrentSlot();

		// The BLASes this slot's TLAS referenced are done on the GPU once the slot comes around again
		auto& blasRefs = m_BLASRefs[ringSlot];
		blasRefs.clear();
		blasRefs.resize(topLevelInstances);

		m_InstanceDescs.resize(topLevelInstances);

		auto* threadPool = sceneGraph->GetThreadPool();
		m_WrittenPerTask.assign(threadPool->GetThreadCount(), {});

		threadPool->ParallelFor(clusters.size(), 64, [&](size_t taskIdx, size_t i) {
			const auto* cluster = clusters[i];
			if (!cluster->Valid())
				return;

			const uint32_t first = cluster->GetInstanceIndex();
			const uint32_t count = cluster->GetInstanceCount();
			if (count == 0 || first > meshInstances || count > meshInstances - first)
				return;

			cluster->WriteInstanceDescs(m_InstanceDescs.data() + first, blasRefs.data() + first, count);
			m_WrittenPerTask[taskIdx].count += count;
		});

		uint32_t writtenInstances = 0;
		for (const auto& written : m_WrittenPerTask)
			writtenInstances += written.count;

		if (writtenInstances != meshInstances)
			logger::critical("TopLevelAS::UpdateInstance - Mismatch in number of instances ({}) and TLAS instances ({}).", meshInstances, writtenInstances);

#if defined(FALLOUT4)
		decalManager->WriteInstanceDescs(m_InstanceDescs.data() + meshInstances, blasRefs.data() + meshInstances);
#endif

		if (!m_Handle[ringSlot] || topLevelInstances > m_NumInstances[ringSlot] - Constants::TLAS_INSTANCES_THRESHOLD) {
			float topLevelInstancesRatio = std::ceil(topLevelInstances / static_cast<float>(Constants::TLAS_INSTANCES_STEP));

			uint32_t topLevelMaxInstances = static_cast<uint32_t>(topLevelInstancesRatio) * Constants::TLAS_INSTANCES_STEP;

			m_NumInstances[ringSlot] = std::max(topLevelMaxInstances + Constants::TLAS_INSTANCES_STEP, Constants::TLAS_INSTANCES_MIN);

			logger::debug("TopLevelAS::UpdateInstance - TLAS Max Instances [{}]: {}", ringSlot, m_NumInstances[ringSlot]);

			nvrhi::rt::AccelStructDesc tlasDesc;
			tlasDesc.isTopLevel = true;
			tlasDesc.topLevelMaxInstances = m_NumInstances[ringSlot];
			tlasDesc.buildFlags = nvrhi::rt::AccelStructBuildFlags::PreferFastTrace;
			auto* device = Renderer::GetSingleton()->GetDevice();
			m_Handle[ringSlot] = device->createAccelStruct(tlasDesc);

			auto instanceBufferDesc = nvrhi::BufferDesc()
				.setByteSize(static_cast<uint64_t>(m_NumInstances[ringSlot]) * sizeof(nvrhi::rt::InstanceDesc))
				.setIsAccelStructBuildInput(true)
				.setInitialState(nvrhi::ResourceStates::AccelStructBuildInput)
				.setKeepInitialState(true)
				.setDebugName("TLAS Instances");
			m_InstanceBuffer[ringSlot] = device->createBuffer(instanceBufferDesc);

			NotifyResized();
		}

		const auto& markers = scene->m_Settings.DebugSettings.Markers;

		if (markers)
			commandList->beginMarker("TLAS Update");

		// The from-buffer build skips the UAV barriers buildTopLevelAccelStruct issues for this command list's
		// BLAS builds, so order them (recorded by BuildClusters) before the TLAS build reads them.
		if (auto* d3dCommandList = static_cast<ID3D12GraphicsCommandList*>(commandList->getNativeObject(nvrhi::ObjectTypes::D3D12_GraphicsCommandList).pointer)) {
			D3D12_RESOURCE_BARRIER barrier = {};
			barrier.Type = D3D12_RESOURCE_BARRIER_TYPE_UAV;
			barrier.UAV.pResource = nullptr;
			d3dCommandList->ResourceBarrier(1, &barrier);
		}

		if (topLevelInstances > 0)
			commandList->writeBuffer(m_InstanceBuffer[ringSlot], m_InstanceDescs.data(), topLevelInstances * sizeof(nvrhi::rt::InstanceDesc));

		commandList->buildTopLevelAccelStructFromBuffer(m_Handle[ringSlot], m_InstanceBuffer[ringSlot], 0, topLevelInstances, nvrhi::rt::AccelStructBuildFlags::PreferFastTrace);

		if (markers)
			commandList->endMarker();
	}
};