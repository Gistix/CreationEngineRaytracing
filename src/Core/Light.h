#pragma once

#include "Light.hlsli"
#include "Core/BLASCluster.h"

struct Light
{
	RE::BSLight* m_Light;

	// Whether the light is active or not, only active lights build a instance list
	bool m_Active;

	// Light data index
	uint16_t m_Index;

	// SceneGraph light update that last assigned m_Index, 0 if never
	uint64_t m_IndexUpdate = 0;

	// Instances that are affected by the light, calculated from instance node worldBound center + radius and light position + radius
	eastl::hash_set<BLASCluster*> m_Instances;

	eastl::hash_set<BLASCluster*> m_PrevInstances;
	nvrhi::rt::AccelStructHandle m_TopLevelAS;
	uint64_t m_LastUpdate = 0;

	eastl::vector<nvrhi::rt::InstanceDesc> m_InstanceDescs;
	uint32_t m_TopLevelInstances = 0;


	bool m_DirtyBinding;

	void UpdateTLAS(nvrhi::ICommandList* commandList);
	void UpdateInstances();
};