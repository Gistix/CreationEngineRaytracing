#pragma once

#include <PCH.h>

#include "Pass/RenderPass.h"
#include "CameraData.hlsli"
#include "RaytracingData.hlsli"
#include "framework/DescriptorTableManager.h"
#include "Util.h"

#include "Pass/Raytracing/Common/SceneTLAS.h"
#include "Pass/Raytracing/Common/LightTLAS.h"

#include "Interop/SHaRCData.hlsli"

#include "Events/ITLASUpdateListener.h"

namespace Pass::Raytracing::Common
{
	class SHaRCGI : public RenderPass, ITLASUpdateListener
	{		
		static constexpr uint RESOLVE_LINEAR_BLOCK_SIZE = 256;
		static constexpr size_t MAX_CAPACITY = 4 * 1024 * 1024;

		eastl::unique_ptr<SHaRCData> m_SHaRCData;
		nvrhi::BufferHandle m_SHaRCBuffer;

		struct SubPass {
			bool m_Initialized = false;

			nvrhi::ShaderHandle m_ComputeShader;
			nvrhi::ComputePipelineHandle m_ComputePipeline;

			nvrhi::rt::PipelineHandle m_RayPipeline;
			nvrhi::rt::ShaderTableHandle m_ShaderTable;

			nvrhi::BindingLayoutHandle m_BindingLayout;
			eastl::array<nvrhi::BindingSetHandle, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSets;
		};

		SubPass m_UpdatePass;
		SubPass m_ResolvePass;

		nvrhi::SamplerHandle m_LinearWrapSampler;
		nvrhi::SamplerHandle m_LinearClampSampler;
		nvrhi::SamplerHandle m_PointWrapSampler;

		nvrhi::BufferHandle m_HashEntriesBuffer;
		nvrhi::BufferHandle m_LockBuffer;
		nvrhi::BufferHandle m_AccumulationBuffer;
		nvrhi::BufferHandle m_ResolveBuffer;

		SceneTLAS* m_SceneTLAS;

		eastl::vector<ShaderDefine> m_Defines;
		bool m_UseRayQuery = true;  // Backend snapshot used by the current layout/pipeline (see Renderer::UseRayQuery)

		virtual void Initialize() override;

		eastl::array<bool, Constants::MAX_FRAMES_IN_FLIGHT> m_BindingSetDirty {};
		bool m_ResetCache = true;
		uint64_t m_LightingRevision = UINT64_MAX;
		uint32_t m_FrameCounter = 0;

		void ClearCache(nvrhi::ICommandList* commandList);
		void CreateUpdateComputePipeline();
		void CreateUpdateRayTracingPipeline();

	public:
		void SceneTexturesChanged() override { m_BindingSetDirty.fill(true); }
		SHaRCGI(Renderer* renderer, SceneTLAS* sceneTLAS);

		void OnTLASResized([[maybe_unused]] TopLevelAS& tlas) override
		{
			m_BindingSetDirty.fill(true);
		}

		auto GetSHaRCConstantBuffer() { return m_SHaRCBuffer; }
		auto GetHashEntriesBuffer() { return m_HashEntriesBuffer; }
		auto GetResolveBuffer() { return m_ResolveBuffer; }

		void SetupUpdate();

		void SetupResolve();

		void CheckBindings();

		virtual void SettingsChanged(const Settings& settings) override;
		void ResolutionChanged(uint2 resolution) override;

		virtual void Execute(nvrhi::ICommandList* commandList) override;

		virtual uint64_t GetAllocatedMemory() const override;
	};
}
